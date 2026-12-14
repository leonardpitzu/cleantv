#include "daemon/http_frontdoor.hpp"
#include "daemon/update_blocker.hpp"
#include "daemon/adblock_manager.hpp"
#include "core/json.hpp"
#include "core/themes.hpp"
#include "daemon/child_process.hpp"
#include "daemon/devtools_firewall.hpp"
#include "daemon/event_loop.hpp"
#include "daemon/stats_collector.hpp"
#include "daemon/mqtt_publish_payload.hpp"
#include "daemon/ha_entity_catalogue.hpp"
#include "daemon/apps_state.hpp"
#include "daemon/http_caps.hpp"
#include "daemon/http_csrf.hpp"
#include "daemon/hdmi_seen.hpp"
#include "daemon/last_app.hpp"
#include "daemon/json_file.hpp"
#include "daemon/luna.hpp"
#include "daemon/logger.hpp"
#include "daemon/mqtt_setup.hpp"
#include "daemon/state_subscriptions.hpp"
#include "domain/names.hpp"
#include "domain/say.hpp"
#include "domain/say_translation.hpp"
#include "service/hdmi_inputs.hpp"
#include "service/ntp.hpp"
#include "service/kernel_files.hpp"
#include "service/app_icons.hpp"
#include "service/app_ids.hpp"
#include "service/app_list.hpp"
#include "service/logs.hpp"
#include "service/lg_settings.hpp"
#include "service/process_metrics.hpp"
#include "service/prometheus.hpp"
#include "service/piccap.hpp"
#include "service/js_values.hpp"
#include "service/control_commands.hpp"
#include "service/config_settings.hpp"
#include "service/remote_input.hpp"
#include "service/oled_care.hpp"
#include "service/privacy_consent.hpp"
#include "service/privacy_service.hpp"
#include "service/background_services.hpp"
#include "service/history.hpp"
#include "service/history_recorder.hpp"
#include "service/js_values.hpp"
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
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <vector>

namespace cleantv {
namespace daemon {
namespace {
void sendSetupError(HttpExchange &exchange, int status, const std::string &message,
                    bool closeConnection = false) {
    std::vector<HttpHeader> headers = {{"Content-Type", "application/json"},
                                       {"Cache-Control", "no-store"},
                                       {"X-Content-Type-Options", "nosniff"}};
    if (closeConnection)
        headers.push_back({"Connection", "close"});
    (void)exchange.respond(status, headers, "{\"ok\":false,\"error\":\"" + message + "\"}");
}

bool setupJsonContentType(const HttpRequest &request) {
    std::string contentType = request.header("content-type");
    std::transform(contentType.begin(), contentType.end(), contentType.begin(),
                   [](unsigned char character) {
                       return static_cast<char>(std::tolower(character));
                   });
    return contentType.compare(0, 16, "application/json") == 0;
}

std::string dataFilePath(const std::string &dataRoot, const std::string &name) {
    const std::string root = dataRoot.empty() ? "/var/lib/cleantv" : dataRoot;
    return root[root.size() - 1] == '/' ? root + name : root + "/" + name;
}

bool sameOriginRequest(const HttpRequest &request) {
    std::string origin = request.header("origin");
    if (origin.empty()) return true;
    if (origin.compare(0, 7, "http://") == 0)
        origin.erase(0, 7);
    else if (origin.compare(0, 8, "https://") == 0)
        origin.erase(0, 8);
    return origin == request.header("host");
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

std::string rootedSystemPath(const std::string &root, const std::string &path) {
    if (root.empty() || root == "/") return path;
    size_t end = root.size();
    while (end > 1 && root[end - 1] == '/') --end;
    return root.substr(0, end) + path;
}

bool readSetupPayload(HttpExchange &exchange, Json &payload,
                      size_t maximumBytes = 1024) {
    const HttpRequest &request = exchange.request();
    if (!loopbackRequest(request)) {
        sendSetupError(exchange, 403, "TV-local setup action required", true);
        return false;
    }
    if (request.method != "POST") {
        sendSetupError(exchange, 405, "method not allowed", true);
        return false;
    }
    if (!exchange.setBodyLimit(maximumBytes)) {
        sendSetupError(exchange, 413, "request body too large", true);
        return false;
    }
    std::string body;
    char buffer[512];
    for (;;) {
        const int count = exchange.readBody(buffer, sizeof(buffer));
        if (count == 0)
            break;
        if (count < 0) {
            sendSetupError(exchange, exchange.bodyLimitExceeded() ? 413 : 400,
                           exchange.bodyLimitExceeded() ? "request body too large"
                                                        : "invalid request body",
                           true);
            return false;
        }
        body.append(buffer, static_cast<size_t>(count));
    }
    payload = Json::parse(body);
    if (!payload.isObject()) {
        sendSetupError(exchange, 400, "malformed JSON");
        return false;
    }
    return true;
}

bool setupTruthy(const Json &value) {
    if (value.isBoolean())
        return value.boolean();
    if (value.isNumber())
        return value.number() != 0;
    if (value.isString())
        return !value.string().empty();
    return value.isArray() || value.isObject();
}

bool serviceMenuAppPresent(const std::string &systemRoot) {
    const std::string root = systemRoot.empty() ? "/" : systemRoot;
    const std::string appPath = root[root.size() - 1] == '/'
        ? root + "usr/palm/applications/com.webos.app.factorywin"
        : root + "/usr/palm/applications/com.webos.app.factorywin";
    return access(appPath.c_str(), F_OK) == 0;
}

int queryHexValue(char value) {
    if (value >= '0' && value <= '9')
        return value - '0';
    if (value >= 'a' && value <= 'f')
        return value - 'a' + 10;
    if (value >= 'A' && value <= 'F')
        return value - 'A' + 10;
    return -1;
}

bool decodeQueryValue(const std::string &input, std::string &output) {
    output.clear();
    for (size_t index = 0; index < input.size(); ++index) {
        if (input[index] == '+') {
            output.push_back(' ');
        } else if (input[index] == '%') {
            if (index + 2 >= input.size())
                return false;
            const int high = queryHexValue(input[index + 1]);
            const int low = queryHexValue(input[index + 2]);
            if (high < 0 || low < 0)
                return false;
            output.push_back(static_cast<char>((high << 4) | low));
            index += 2;
        } else {
            output.push_back(input[index]);
        }
    }
    return true;
}

// Started by cleantvctl with no Node at all (TVWEB_NODE_FREE=1).
bool nodeFreeStart() {
    const char *value = std::getenv("TVWEB_NODE_FREE");
    return value && std::string(value) == "1";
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
        if (decodeQueryValue(query.substr(start, keyEnd - start), key) && key == wanted &&
            decodeQueryValue(query.substr(valueStart, pairEnd - valueStart), decoded)) {
            value = decoded;
            found = true;
        }
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    return found;
}

bool uniqueQueryParameter(const std::string &query, const std::string &wanted,
                          std::string &value) {
    unsigned matches = 0;
    bool valid = true;
    size_t start = 0;
    while (start <= query.size()) {
        const size_t end = query.find('&', start);
        const size_t pairEnd = end == std::string::npos ? query.size() : end;
        const size_t equals = query.find('=', start);
        const size_t keyEnd = equals == std::string::npos || equals > pairEnd ? pairEnd : equals;
        const size_t valueStart = keyEnd < pairEnd ? keyEnd + 1 : pairEnd;
        std::string key;
        std::string decoded;
        if (decodeQueryValue(query.substr(start, keyEnd - start), key) && key == wanted) {
            ++matches;
            if (!decodeQueryValue(query.substr(valueStart, pairEnd - valueStart), decoded))
                valid = false;
            else
                value = decoded;
        }
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    return valid && matches == 1;
}

std::vector<std::string> splitCommaSeparated(const std::string &value) {
    std::vector<std::string> result;
    size_t start = 0;
    while (start <= value.size()) {
        const size_t end = value.find(',', start);
        const size_t length = (end == std::string::npos ? value.size() : end) - start;
        result.push_back(value.substr(start, length));
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    return result;
}

std::string findDmesgExecutable() {
    std::vector<std::string> candidates;
    const char *pathValue = std::getenv("PATH");
    if (pathValue && *pathValue) {
        const std::string path(pathValue);
        size_t start = 0;
        while (start <= path.size()) {
            const size_t end = path.find(':', start);
            const std::string directory = path.substr(
                start, (end == std::string::npos ? path.size() : end) - start);
            candidates.push_back((directory.empty() ? "." : directory) + "/dmesg");
            if (end == std::string::npos)
                break;
            start = end + 1;
        }
    }
    candidates.push_back("/bin/dmesg");
    candidates.push_back("/usr/bin/dmesg");
    candidates.push_back("/sbin/dmesg");
    candidates.push_back("/usr/sbin/dmesg");
    for (const std::string &candidate : candidates) {
        if (access(candidate.c_str(), X_OK) == 0)
            return candidate;
    }
    return "";
}

bool allProcessesRequested(const std::string &query) {
    bool all = false;
    size_t start = 0;
    while (start <= query.size()) {
        const size_t end = query.find('&', start);
        const size_t pairEnd = end == std::string::npos ? query.size() : end;
        const size_t equals = query.find('=', start);
        const size_t keyEnd = equals == std::string::npos || equals > pairEnd ? pairEnd : equals;
        std::string key;
        std::string value;
        const size_t valueStart = keyEnd < pairEnd ? keyEnd + 1 : pairEnd;
        if (decodeQueryValue(query.substr(start, keyEnd - start), key) && key == "all" &&
            decodeQueryValue(query.substr(valueStart, pairEnd - valueStart), value))
            all = value == "1" || value == "true";
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    return all;
}

void sendMetricsJson(HttpExchange &exchange, const std::string &body) {
    (void)exchange.respond(200,
                           {{"Content-Type", "application/json"},
                            {"Cache-Control", "no-store"},
                            {"X-Content-Type-Options", "nosniff"}},
                           body);
}

void sendProcessMetrics(HttpExchange &exchange, bool all, const std::string &procRoot) {
    sendMetricsJson(exchange, service::collectMemory(procRoot, all).dump());
}

// A number from the environment, for the tests to shorten a wait that is seconds on a TV.
long environmentNumber(const char *name, long fallback) {
    const char *text = std::getenv(name);
    if (!text || !*text) return fallback;
    char *end = nullptr;
    const long value = std::strtol(text, &end, 10);
    return end && !*end && value >= 0 ? value : fallback;
}

bool waitForLuna(LunaClient &luna, const std::string &uri, const Json &payload,
                 LunaReply &reply) {
    struct Result {
        std::mutex mutex;
        std::condition_variable condition;
        bool complete = false;
        LunaReply reply;
    };
    const std::shared_ptr<Result> result = std::make_shared<Result>();
    if (!luna.call(uri, payload,
                   [result](const LunaReply &value) {
                       std::lock_guard<std::mutex> lock(result->mutex);
                       result->reply = value;
                       result->complete = true;
                       result->condition.notify_one();
                   }))
        return false;
    std::unique_lock<std::mutex> lock(result->mutex);
    if (!result->condition.wait_for(lock, std::chrono::seconds(5),
                                    [&result] { return result->complete; }))
        return false;
    reply = result->reply;
    return reply.error.empty() && reply.response.isObject();
}

struct LunaBatchState {
    std::mutex mutex;
    std::condition_variable condition;
    std::vector<LunaReply> replies;
    size_t remaining = 0;
};

void readMediaStateForControl(LunaClient &luna, bool &acbAbsent,
                              std::string &playState, std::string &playerType) {
    playState.clear();
    playerType.clear();
    const auto truthy = [](const Json &value) {
        if (value.isBoolean()) return value.boolean();
        if (value.isNumber()) return value.number() != 0;
        if (value.isString()) return !value.string().empty();
        return value.valid();
    };
    const auto asString = [](const Json &value) {
        if (value.isString()) return value.string();
        if (value.isNumber()) return value.dump();
        if (value.isBoolean()) return value.boolean() ? std::string("true")
                                                       : std::string("false");
        return std::string();
    };

    if (!acbAbsent) {
        LunaReply acb;
        if (waitForLuna(luna, "com.webos.service.acb/getForegroundAppInfo",
                        Json::object(), acb)) {
            const Json acbs = acb.response["acbs"];
            const Json returnValue = acb.response["returnValue"];
            if (acbs.isArray() &&
                (!returnValue.isBoolean() || returnValue.boolean())) {
                const Json pipe = acbs[0];
                if (truthy(pipe["playStateNow"])) {
                    playState = asString(pipe["playStateNow"]);
                    playerType = asString(pipe["playerType"]);
                }
                return;
            }
            if (acb.response["errorText"].string().find("Service does not exist") !=
                std::string::npos)
                acbAbsent = true;
        }
    }

    LunaReply media;
    if (!waitForLuna(luna, "com.webos.media/getForegroundAppInfo",
                     Json::object(), media))
        return;
    const Json apps = media.response["foregroundAppInfo"];
    const Json returnValue = media.response["returnValue"];
    if (!apps.isArray() || (returnValue.isBoolean() && !returnValue.boolean()))
        return;
    for (const Json &app : apps.items()) {
        if (!truthy(app["playState"]))
            continue;
        playState = asString(app["playState"]);
        playerType = asString(app["type"]);
        return;
    }
}

bool waitForCommandPolicyLuna(LunaClient &luna, CommandPolicyExecutor *policy,
                              const CommandPolicyContext &context,
                              const std::string &action, const std::string &uri,
                              const Json &payload, const std::string &resource,
                              bool requiresPower, LunaReply &reply,
                              const std::string &appId = std::string(),
                              bool urgent = false,
                              std::chrono::milliseconds timeout =
                                  std::chrono::milliseconds(5000),
                              bool requiresControl = true) {
    if (!policy)
        return waitForLuna(luna, uri, payload, reply);
    struct Result {
        std::mutex mutex;
        std::condition_variable condition;
        bool complete = false;
        LunaReply reply;
    };
    const std::shared_ptr<Result> result = std::make_shared<Result>();
    CommandPolicySpec command;
    command.action = action;
    command.uri = uri;
    command.payload = payload;
    command.appId = appId;
    command.timeout = timeout;
    command.urgent = urgent;
    command.requiresPower = requiresPower;
    command.requiresControl = requiresControl;
    command.resource = resource;
    const CommandDecision decision = policy->submit(
        command, context, false, [result](const LunaReply &value) {
            std::lock_guard<std::mutex> lock(result->mutex);
            result->reply = value;
            result->complete = true;
            result->condition.notify_one();
        });
    if (decision.kind != CommandDecisionKind::Queued) {
        reply = LunaReply{};
        reply.error = decision.reason;
        return false;
    }
    std::unique_lock<std::mutex> lock(result->mutex);
    const std::chrono::milliseconds wait = timeout + std::chrono::milliseconds(1000);
    if (!result->condition.wait_for(lock, wait, [&result] { return result->complete; })) {
        reply = LunaReply{};
        reply.error = "command policy completion timed out";
        return false;
    }
    reply = result->reply;
    return !reply.timedOut && reply.error.empty() && reply.response.isObject();
}

CommandPolicyContext controlPolicyContext(const ServerConfig &config) {
    CommandPolicyContext context;
    context.allowControl = config.allowControl;
    context.allowPower = config.allowPower;
    const Json firmware = config.document["device"]["sw_version"];
    if (firmware.isString())
        context.firmwareVersion = firmware.string();
    return context;
}

std::string findSystemExecutable(const std::string &root,
                                 const std::vector<std::string> &paths) {
    for (const std::string &path : paths) {
        const std::string candidate = rootedSystemPath(root, path);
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
                             std::string configPath, HttpProxy proxy, LunaClient &luna,
                             ChildProcessRunner &children, std::string assetsRoot,
                             std::string procRoot, std::string systemRoot, unsigned cpuWindowMs,
                             Logger *logger, service::HistoryRecorder *historyRecorder,
                             CommandPolicyExecutor *commandPolicy,
                             StateSubscriptions *stateSubscriptions,
                             AdBlockManager *adBlockManager, DevtoolsFirewall *devtoolsFirewall,
                             EventLoop *eventLoop)
    : config_(std::move(config)), version_(std::move(version)), dataRoot_(std::move(dataRoot)),
      configPath_(std::move(configPath)), hdmiSeenPath_(dataFilePath(dataRoot_, "hdmi_seen")),
      lastAppPath_(dataFilePath(dataRoot_, "last_app.json")),
      hiddenAppsPath_(dataFilePath(dataRoot_, "hidden_apps")),
      proxySecret_(std::getenv("TVWEB_PROXY_SECRET") ? std::getenv("TVWEB_PROXY_SECRET") : ""),
      proxy_(std::move(proxy)), luna_(luna), children_(children), logger_(logger),
      historyRecorder_(historyRecorder), commandPolicy_(commandPolicy),
      stateSubscriptions_(stateSubscriptions), adBlockManager_(adBlockManager),
      devtoolsFirewall_(devtoolsFirewall), eventLoop_(eventLoop), assetsRoot_(assetsRoot),
      staticAssets_(assetsRoot), procRoot_(std::move(procRoot)),
      systemRoot_(std::move(systemRoot)), cpuWindowMs_(cpuWindowMs) {
    lgSettingsCacheSettings_ = Json::object();
    lgSettingsCacheDescriptions_ = Json::object();
    lgSettingsCacheDescriptionCoverage_ = Json::object();
    lgSettingsCacheDimensions_ = Json::object();
    inputNameCache_ = Json::object();
}

HttpFrontDoor::~HttpFrontDoor() {
}

std::string HttpFrontDoor::collectCpuMetrics() const {
    std::unique_lock<std::mutex> lock(cpuMetricsMutex_);
    const uint64_t generation = cpuMetricsGeneration_;
    if (cpuMetricsInFlight_) {
        cpuMetricsCondition_.wait(lock, [this, generation] {
            return cpuMetricsGeneration_ != generation;
        });
        return cpuMetricsResponse_;
    }

    cpuMetricsInFlight_ = true;
    lock.unlock();

    std::string response;
    try {
        response = service::collectCpu(procRoot_, cpuWindowMs_).dump();
    } catch (const std::exception &) {
        Json failure = Json::object();
        failure.set("ok", Json::flag(false));
        failure.set("error", Json::text("could not collect CPU metrics"));
        response = failure.dump();
    }

    lock.lock();
    cpuMetricsResponse_ = response;
    ++cpuMetricsGeneration_;
    cpuMetricsInFlight_ = false;
    lock.unlock();
    cpuMetricsCondition_.notify_all();
    return response;
}

Json HttpFrontDoor::withStatsWindows(const Json &system, const std::string &reader) const {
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

    const int64_t atMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now().time_since_epoch())
                             .count();
    const unsigned totalCores = static_cast<unsigned>(
        std::max(0.0, cpu["coresTotal"].number()));
    const bool publishReader = reader == "publish";
    const Json window = statsCpuWindows_.sample(totalCores, atMs, reader,
                                                publishReader ? 0 : cpuWindowMs_, ticks);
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
        resultNet.set("rate", statsNetworkRates_.sample(atMs, reader,
                                                         publishReader ? 0 : 1500, counters));
        result.set("net", resultNet);
    }
    return result;
}

void HttpFrontDoor::sendLogs(HttpExchange &exchange) const {
    const HttpRequest &request = exchange.request();
    service::LogsQuery query;
    query.root = systemRoot_;

    std::string value;
    if (queryParameter(request.query, "sources", value) && !value.empty())
        query.sources = splitCommaSeparated(value);
    if (queryParameter(request.query, "limit", value))
        query.limit = value;
    if (queryParameter(request.query, "filter", value))
        query.filter = value;
    if (queryParameter(request.query, "since", value))
        query.since = value;
    if (queryParameter(request.query, "redact", value))
        query.redact = value == "1" || value == "true";

    const bool wantsKernel = std::find(query.sources.begin(), query.sources.end(), "kernel") !=
                             query.sources.end();
    if (wantsKernel) {
        const std::string executable = findDmesgExecutable();
        if (executable.empty()) {
            query.kernelError = "dmesg executable not found";
        } else {
            ChildOptions options;
            options.arguments = {executable};
            options.timeout = std::chrono::milliseconds(3500);
            options.maximumOutputBytes = 2 * 1024 * 1024;
            const ChildResult result = children_.run(options);
            if (result.succeeded()) {
                query.kernelText = result.standardOutput;
            } else if (!result.error.empty()) {
                query.kernelError = result.error;
            } else if (result.timedOut) {
                query.kernelError = "dmesg timed out";
            } else if (result.outputLimitExceeded) {
                query.kernelError = "dmesg output exceeded limit";
            } else if (result.signal != 0) {
                query.kernelError = "dmesg terminated by signal " +
                                    std::to_string(result.signal);
            } else {
                query.kernelError = "dmesg exited with code " +
                                    std::to_string(result.exitCode);
            }
        }
    }

    sendMetricsJson(exchange, service::collectLogs(query).dump());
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
    const bool answered = waitForLuna(luna_, "com.webos.service.config/getConfigs",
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

void HttpFrontDoor::sendHdmiInputs(HttpExchange &exchange) const {
    const Json receiverMap = hdmiReceiverMap();
    LunaReply devices, foreground;
    (void)waitForLuna(luna_, "com.webos.service.eim/getAllInputStatus",
                      Json::object(), devices);
    (void)waitForLuna(luna_, "com.webos.applicationManager/getForegroundAppInfo",
                      Json::object(), foreground);
    const Json result = service::hdmiInputs(service::collectSystem(systemRoot_, dataRoot_),
                                            devices.response["devices"],
                                            foreground.response, receiverMap);
    sendMetricsJson(exchange, result.dump());
}

void HttpFrontDoor::setStatusProviders(std::function<Json()> ntp,
                                       std::function<Json()> syslog) {
    ntpStatus_ = std::move(ntp);
    syslogStatus_ = std::move(syslog);
}

namespace {
std::string trimmedText(const std::string &value) {
    size_t start = 0, end = value.size();
    while (start < end && std::isspace(static_cast<unsigned char>(value[start]))) ++start;
    while (end > start && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
    return value.substr(start, end - start);
}

// Resident set size in bytes, or -1 where /proc/self/statm is unreadable.
double residentBytes() {
    std::ifstream statm("/proc/self/statm");
    unsigned long long size = 0, resident = 0;
    if (!(statm >> size >> resident)) return -1;
    return static_cast<double>(resident) * static_cast<double>(sysconf(_SC_PAGESIZE));
}
} // namespace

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

// The shared server-status response: the Server tab's switches and the
// daemon's own vitals. Node assembled the same document from its modules.
Json HttpFrontDoor::serverStatus() const {
    const Json document = currentConfigDocument();
    Json status = Json::object();
    status.set("ok", Json::flag(true));
    status.set("writable", Json::flag(config_.allowControl));
    status.set("version", Json::text(displayVersion()));
    service::AdBlockStore fallbackStore(dataRoot_, systemRoot_);
    const service::AdBlockStore &adBlockStore = adBlockManager_
        ? adBlockManager_->store() : fallbackStore;
    status.set("tvUpdatesBlocked", Json::flag(adBlockStore.tvUpdatesBlocked()));

    // "pending" is the firewall's state before its first pass; Node had null.
    std::string devtools = devtoolsFirewall_ ? devtoolsFirewall_->status() : "pending";
    status.set("devtools", devtools == "pending" ? Json() : Json::text(devtools));
    status.set("allowNetworkDebugger", Json::flag(document["allowNetworkDebugger"].boolean()));

    status.set("prometheusEnabled", Json::flag(document["prometheus"]["enabled"].isBoolean() &&
                                               document["prometheus"]["enabled"].boolean()));
    status.set("watchHistory", historyRecorder_ ? historyRecorder_->status() : Json());

    status.set("ntp", ntpStatus_ ? ntpStatus_() : Json());
    const Json ntpConfig = document["ntp"];
    const std::string ntpServer = ntpConfig["server"].isString()
        ? trimmedText(ntpConfig["server"].string()) : std::string();
    Json ntpSettings = Json::object();
    ntpSettings.set("server", Json::text(ntpServer));
    ntpSettings.set("port", Json::numeric(ntpConfig["port"].number(0) != 0
        ? ntpConfig["port"].number() : 123));
    ntpSettings.set("enabled", Json::flag(
        !ntpServer.empty() &&
        !(ntpConfig["enabled"].isBoolean() && !ntpConfig["enabled"].boolean())));
    status.set("ntpSettings", ntpSettings);
    status.set("syslog", syslogStatus_ ? syslogStatus_() : Json());

    Json daemon = Json::object();
    daemon.set("uptime", Json::numeric(static_cast<double>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - startedAt_).count())));
    daemon.set("pid", Json::numeric(static_cast<double>(getpid())));
    daemon.set("port", Json::numeric(config_.port != 0 ? config_.port : 8080));
    const double rss = residentBytes();
    daemon.set("rss", rss >= 0 ? Json::numeric(rss) : Json());
    // The JavaScript heap figures have no native counterpart.
    daemon.set("heapUsed", Json());
    daemon.set("heapTotal", Json());
    status.set("daemon", daemon);
    return status;
}

namespace {
// Whether nothing is listening on host:port. SO_REUSEADDR as a Node listener
// sets it, so a socket left in TIME_WAIT does not count as taken.
bool localPortIsFree(const std::string &host, int port) {
    const bool dual = host == "::" || host.empty();
    int fd = dual ? socket(AF_INET6, SOCK_STREAM, 0) : -1;
    bool ipv6 = fd >= 0;
    if (!ipv6) fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    const int enable = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &enable, sizeof(enable));
    bool bound = false;
    if (ipv6) {
        const int off = 0;
        (void)setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof(off));
        sockaddr_in6 address = {};
        address.sin6_family = AF_INET6;
        address.sin6_addr = in6addr_any;
        address.sin6_port = htons(static_cast<uint16_t>(port));
        bound = bind(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0;
    } else {
        sockaddr_in address = {};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = dual || host == "0.0.0.0"
            ? htonl(INADDR_ANY) : inet_addr(host.c_str());
        address.sin_port = htons(static_cast<uint16_t>(port));
        bound = bind(fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0;
    }
    close(fd);
    return bound;
}
} // namespace

bool HttpFrontDoor::serverSettingControl(const std::string &action, const Json &value,
                                         Json &response) const {
    const bool on = (value.isBoolean() && value.boolean()) ||
                    (value.isString() && (value.string() == "on" || value.string() == "true"));
    const auto fail = [&response](const std::string &message) {
        response = Json::object();
        response.set("ok", Json::flag(false));
        response.set("error", Json::text(message));
        return true;
    };
    const auto reloadNode = [this]() {
        std::string reloadError;
        if (!proxy_.requestNodeConfigReload(reloadError) && logger_)
            logger_->warning("config: saved a setting but Node did not reload it: " + reloadError);
    };
    // Saves one section's keys; false (with the reply set) when the write failed.
    const auto saveSection = [&](const std::string &section, const Json &patch) {
        std::string error;
        if (ConfigStore(configPath_).patchObjectSection(section, patch, nullptr, &error)) {
            reloadNode();
            return true;
        }
        fail("could not save setting: " + error);
        return false;
    };
    const auto answer = [&]() {
        response = serverStatus();
        return true;
    };
    Json patch = Json::object();

    if (action == "setPrometheusEnabled") {
        patch.set("enabled", Json::flag(on));
        return saveSection("prometheus", patch) ? answer() : true;
    }
    if (action == "setNtpEnabled" || action == "setNtpServer") {
        if (action == "setNtpServer") {
            const service::NtpServerInput target = service::parseNtpServerInput(
                value.isString() ? value.string() : value.isNumber() ? compactNumber(value.number()) : "");
            if (target.configured && !target.valid) {
                return fail(target.error == "port"
                    ? say::msg("srv.ntp.badPort",
                               "The port after the colon must be a number from 1 to 65535")
                    : say::msg("srv.ntp.badServer", "That is not a server name or address"));
            }
            // A server saved is a server wanted: saving one switches it on.
            if (target.configured) {
                patch.set("server", Json::text(target.settings.server));
                patch.set("port", Json::numeric(target.settings.port));
                patch.set("enabled", Json::flag(true));
            } else {
                patch.set("server", Json::text(""));
            }
        } else {
            patch.set("enabled", Json::flag(on));
        }
        if (!saveSection("ntp", patch)) return true;
        // The client picks the saved setting up within a second; wait for its
        // first answer from the new server so the tab shows whether it replied.
        service::NtpSettings wanted;
        if (service::readNtpSettings(currentConfigDocument(), wanted) && ntpStatus_) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (std::chrono::steady_clock::now() < deadline) {
                const Json status = ntpStatus_();
                if (status.isObject() && status["server"].string() == wanted.server &&
                    static_cast<int>(status["port"].number(123)) == wanted.port &&
                    (status["last"].isObject() || status["error"].isString()))
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
        return answer();
    }
    if (action == "setHistoryEnabled" || action == "clearHistory") {
        if (!historyRecorder_) return fail("no history configured");
        std::string error;
        if (action == "setHistoryEnabled") {
            patch.set("enabled", Json::flag(on));
            if (!saveSection("history", patch)) return true;
            if (!historyRecorder_->setEnabled(on, &error))
                return fail("could not update watch time: " + error);
        } else if (!historyRecorder_->clear(&error)) {
            return fail("could not clear watch time: " + error);
        }
        return answer();
    }
    if (action == "setNetworkDebuggerAllowed") {
        std::string error;
        if (!ConfigStore(configPath_).setNetworkDebuggerAllowed(on, &error))
            return fail("could not save setting: " + error);
        reloadNode();
        if (devtoolsFirewall_ && commandPolicy_) {
            CommandPolicySpec localCommand;
            localCommand.action = "devtools-firewall";
            localCommand.uri = "native/devtools/firewall";
            localCommand.timeout = std::chrono::milliseconds(25000);
            localCommand.requiresControl = false;
            localCommand.resource = "devtools-firewall";
            LunaReply localReply;
            (void)commandPolicy_->executeLocal(
                localCommand, controlPolicyContext(config_), false,
                [this, on]() {
                    const Json result = devtoolsFirewall_->setNetworkAllowed(on);
                    return result["ok"].isBoolean() && result["ok"].boolean();
                }, localReply);
        }
        return answer();
    }
    if (action == "setDashboardPort") {
        const std::string text = value.isString() ? trimmedText(value.string())
            : value.isNumber() ? compactNumber(value.number()) : std::string();
        bool digits = !text.empty() && text.size() <= 5;
        for (char c : text) digits = digits && std::isdigit(static_cast<unsigned char>(c));
        const int port = digits ? std::atoi(text.c_str()) : 0;
        if (!(port >= 1024 && port <= 65533) || (port >= 9996 && port <= 9998))
            return fail(say::msg("srv.port.invalid",
                "The port must be a number from 1024 to 65533, other than 9996 to 9998"));
        if (port == config_.port) return answer();
        if (!localPortIsFree(config_.host, port))
            return fail(say::msg("srv.port.inUse",
                "Another service on the TV is already using that port"));
        Json change = Json::object();
        change.set("port", Json::numeric(port));
        std::string error;
        if (!ConfigStore(configPath_).setTopLevel(change, &error))
            return fail("could not save setting: " + error);
        answer();
        response.set("restarting", Json::flag(true));
        response.set("newPort", Json::numeric(port));
        if (!restartServer(600, error) && logger_)
            logger_->error("port: " + error);
        return true;
    }
    if (action == "privacyAllOff") {
        {
            std::lock_guard<std::mutex> lock(privacyCacheMutex_);
            privacyCacheValid_ = false;
        }
        HttpRequest read;
        read.method = "GET";
        read.uri = "/api/privacy";
        read.version = "1.1";
        read.remoteAddress = "127.0.0.1";
        HttpExchange readExchange(std::move(read), std::string());
        sendPrivacyProjection(readExchange);
        const Json projection = Json::parse(readExchange.responseBody());
        std::vector<Json> todo;
        for (const Json &area : projection["simple"]["areas"].items())
            for (const Json &item : area["items"].items()) todo.push_back(item);
        // The ad block goes first: it is the slow one, and others may depend on its state.
        std::stable_sort(todo.begin(), todo.end(), [](const Json &a, const Json &b) {
            return (a["action"].string() == "setAdBlock" ? 1 : 0) >
                   (b["action"].string() == "setAdBlock" ? 1 : 0);
        });
        Json failed = Json::array();
        std::string failedText;
        for (const Json &item : todo) {
            Json step = Json::object();
            if (item["service"].isString()) {
                // Background services are switched off through their own route.
                Json toggle = Json::object();
                toggle.set("id", item["service"]);
                toggle.set("disabled", Json::flag(true));
                const std::string toggleBody = toggle.dump();
                HttpRequest request;
                request.method = "POST";
                request.uri = "/api/services/toggle";
                request.version = "1.1";
                request.remoteAddress = "127.0.0.1";
                request.headers.push_back({"Host", "127.0.0.1"});
                request.contentLength = static_cast<long long>(toggleBody.size());
                request.headers.push_back({"Content-Type", "application/json"});
                HttpExchange toggleExchange(std::move(request), toggleBody);
                setBackgroundService(toggleExchange);
                step = Json::parse(toggleExchange.responseBody());
            } else {
                Json control = Json::object();
                control.set("action", item["action"]);
                control.set("value", item["value"]);
                step = executeMqttControl(control);
            }
            if (!step.isObject() || !step["ok"].boolean()) {
                failed.add(item["label"]);
                failedText += (failedText.empty() ? "" : ", ") + item["label"].string();
            }
        }
        {
            std::lock_guard<std::mutex> lock(privacyCacheMutex_);
            privacyCacheValid_ = false;
        }
        response = Json::object();
        response.set("ok", Json::flag(failed.size() == 0));
        response.set("done", Json::numeric(static_cast<double>(todo.size() - failed.size())));
        response.set("failed", failed);
        if (failed.size() != 0)
            response.set("error", Json::text("could not switch off: " + failedText));
        return true;
    }
    if (action == "reboot") {
        if (!config_.allowPower)
            return fail(say::msg("srv.powerOff", "power actions disabled (set allowPower)"));
        // Answer first; the shell then syncs and reboots.
        ChildProcessRunner *const children = &children_;
        std::thread([children]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            ChildOptions options;
            options.arguments = {"/bin/sh", "-c", "sync; /sbin/reboot"};
            options.timeout = std::chrono::milliseconds(30000);
            (void)children->run(options);
        }).detach();
        response = Json::object();
        response.set("ok", Json::flag(true));
        response.set("note", Json::text("rebooting"));
        return true;
    }
    return false;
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

bool HttpFrontDoor::nodeFreeRestart(bool checkOnly, int &status, std::string &body,
                                    std::string &error) const {
    Json answer = Json::object();
    if (!checkOnly && !restartServer(250, error)) {
        status = 500;
        answer.set("ok", Json::flag(false));
        answer.set("error", Json::text(error));
        body = answer.dump();
        return true;
    }
    status = 200;
    answer.set("ok", Json::flag(true));
    body = answer.dump();
    return true;
}

bool HttpFrontDoor::nodeFreeHistoryOverlay(int64_t, int64_t, const Json &ids, Json &overlay,
                                           std::string &) const {
    // The installed apps' names for the ids the history holds: all Node added.
    const Json known = statsCollector()->appTitles();
    Json titles = Json::object();
    if (ids.isObject() && known.isObject()) {
        for (const std::string &key : ids.keys())
            if (known[key].isString()) titles.set(key, known[key]);
    }
    overlay = Json::object();
    overlay.set("titles", titles);
    return true;
}

std::string HttpFrontDoor::localHostname(const std::string &address) const {
    return hostnames_.name(address);
}

std::string HttpFrontDoor::mainProfileName() const {
    StatsCollector *collector = statsCollector();
    return names::tvDefaultName(collector ? collector->deviceModel() : std::string());
}

StatsCollector *HttpFrontDoor::statsCollector() const {
    std::call_once(statsCollectorOnce_, [this]() {
        StatsDeps deps;
        deps.luna = [this](const std::string &uri, const Json &payload, Json &reply) {
            LunaReply answer;
            const bool answered = waitForLuna(luna_, uri, payload, answer);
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
        deps.version = displayVersion();
        deps.address4 = []() { return localIpv4Address(); };
        deps.hostname = [this](const std::string &address) { return localHostname(address); };
        deps.hdmiReceiverMap = [this]() { return hdmiReceiverMap(); };
        deps.liveMedia = [this]() -> Json {
            if (!stateSubscriptions_ || !stateSubscriptions_->isLive("media")) return Json();
            const Json encoded = stateSubscriptions_->snapshot()["media"]["snapshot"];
            return encoded.isString() ? Json::parse(encoded.string()) : Json();
        };
        deps.adBlock = [this]() {
            service::AdBlockStore fallbackStore(dataRoot_, systemRoot_);
            const service::AdBlockStore &store = adBlockManager_ ? adBlockManager_->store() : fallbackStore;
            const Json state = store.privacyState(adBlockManager_ ? adBlockManager_->sdpGraceActive() : true);
            Json shape = Json::object();
            shape.set("enabled", state["enabled"]);
            shape.set("count", state["count"]);
            return shape;
        };
        deps.powerOn = [this]() {
            // tvpower gives the reason and the times only when asked; they are
            // read at start and after each transition, and the times moved on.
            std::lock_guard<std::mutex> lock(powerOnMutex_);
            const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            if (!powerOnFacts_.valid() || now - powerOnReadAt_ > 300000) {
                LunaReply reason, time;
                (void)waitForLuna(luna_, "com.webos.service.tvpower/power/getPowerOnReason", Json::object(), reason);
                (void)waitForLuna(luna_, "com.webos.service.tvpower/power/getPowerOnTime", Json::object(), time);
                Json facts = Json::object();
                facts.set("onReason", reason.response["returnValue"].isBoolean() &&
                                      !reason.response["returnValue"].boolean()
                    ? Json() : (reason.response["reason"].isString() && !reason.response["reason"].string().empty()
                        ? reason.response["reason"] : Json()));
                const Json t = time.response["time"];
                Json parsed;
                if (t.isObject() && !(time.response["returnValue"].isBoolean() && !time.response["returnValue"].boolean())) {
                    parsed = Json::object();
                    const auto seconds = [](const Json &v) {
                        if (v.isNumber()) return Json::numeric(v.number());
                        if (v.isString() && !v.string().empty()) {
                            char *end = nullptr;
                            const double n = std::strtod(v.string().c_str(), &end);
                            if (end != v.string().c_str()) return Json::numeric(n);
                        }
                        return Json();
                    };
                    parsed.set("uptime", seconds(t["uptime"]));
                    parsed.set("ontime", seconds(t["ontime"]));
                }
                facts.set("onTime", parsed);
                powerOnFacts_ = facts;
                powerOnReadAt_ = now;
            }
            Json out = Json::object();
            out.set("onReason", powerOnFacts_["onReason"]);
            const Json stored = powerOnFacts_["onTime"];
            if (stored.isObject()) {
                const double since = static_cast<double>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count() - powerOnReadAt_) / 1000.0;
                const auto movedOn = [](double v, double by) { return std::round((v + by) * 100) / 100; };
                Json moved = Json::object();
                moved.set("uptime", stored["uptime"].isNumber()
                    ? Json::numeric(movedOn(stored["uptime"].number(), since)) : Json());
                moved.set("ontime", stored["ontime"].isNumber() && stored["ontime"].number() != 0
                    ? Json::numeric(movedOn(stored["ontime"].number(), since)) : stored["ontime"]);
                out.set("onTime", moved);
            } else {
                out.set("onTime", Json());
            }
            return out;
        };
        struct OledStatsState {
            std::mutex mutex;
            int panel = -1;  // -1 undecided, 0 not OLED, 1 OLED
            Json cached;
            service::OledCareSources cachedSources;
            std::chrono::steady_clock::time_point cachedAt;
            // When the panel hours were last read; they are kept longer than the rest.
            std::chrono::steady_clock::time_point hoursAt;
            unsigned long long writesSeen = 0;
        };
        const std::shared_ptr<OledStatsState> oledState = std::make_shared<OledStatsState>();
        deps.isOled = [this, oledState]() {
            std::lock_guard<std::mutex> lock(oledState->mutex);
            if (oledState->panel >= 0) return oledState->panel == 1;
            const Json forced = service::javascriptTruthy(config_.document["panel"])
                ? config_.document["panel"] : config_.document["device"]["panel"];
            if (service::javascriptTruthy(forced)) {
                oledState->panel = service::oledModel(service::javascriptString(forced)) ? 1 : 0;
            } else if (service::hasOledPanelTypeMarker(systemRoot_)) {
                oledState->panel = 1;
            } else {
                Json request = Json::object();
                Json keys = Json::array();
                keys.add(Json::text("modelName"));
                request.set("keys", keys);
                LunaReply reply;
                const bool answered = waitForLuna(
                    luna_, "com.webos.service.tv.systemproperty/getSystemProperties", request, reply);
                std::string model = service::javascriptTruthy(reply.response["modelName"])
                    ? service::javascriptString(reply.response["modelName"]) : std::string();
                // "webOS TV" is the placeholder telemetry sets when it could not read one.
                if (model == "webOS TV") model.clear();
                if (model.empty() && service::javascriptTruthy(config_.document["device"]["model"]))
                    model = service::javascriptString(config_.document["device"]["model"]);
                // A lost answer at start must not settle the panel type for good.
                if (model.empty() && (!answered || !reply.response["returnValue"].boolean()))
                    return false;
                oledState->panel = service::oledModel(model) || service::hasOledPanelRecords(systemRoot_) ? 1 : 0;
            }
            return oledState->panel == 1;
        };
        deps.oledStats = [this, oledState](const Json &pictureSettings, const Json &) {
            std::lock_guard<std::mutex> lock(oledState->mutex);
            const auto now = std::chrono::steady_clock::now();
            // The refresher status and the GSR and TPC switches change when the owner runs or
            // sets them, from the dashboard (a write, which reads them again at once) or LG's
            // service menu, so they are kept 2 minutes. The panel hours count whole hours and
            // are kept 5. At 30 s for all, a dashboard polling every 10 s made 8 luna-sends a
            // minute for these alone.
            const unsigned long long writes = statsWrites_.load(std::memory_order_acquire);
            const bool fresh = oledState->cached.valid() && oledState->writesSeen == writes &&
                               now - oledState->cachedAt < std::chrono::minutes(2);
            const bool hoursFresh = oledState->hoursAt != std::chrono::steady_clock::time_point() &&
                                    now - oledState->hoursAt < std::chrono::minutes(5);
            if (fresh) {
                // Inside the 2 minutes the Luna reads stand; the picture settings and
                // the compensation state, which are cheap, are brought up to date.
                // Copies throughout: a Json is a handle, and the answer that holds
                // the last one may be on its way out on another thread.
                Json out = Json::parse(oledState->cached.dump());
                if (service::javascriptTruthy(pictureSettings["screenShift"]))
                    out.set("screen_shift", pictureSettings["screenShift"]);
                if (service::javascriptTruthy(pictureSettings["logoLuminanceAdjust"]))
                    out.set("logo_dimming", pictureSettings["logoLuminanceAdjust"]);
                const Json now = service::oledStatsObject(oledState->cachedSources);
                out.set("comp_status", now["comp_status"]);
                out.set("comp_status_label", now["comp_status_label"]);
                oledState->cached = Json::parse(out.dump());
                return out;
            }
            service::OledCareSources sources;
            sources.systemRoot = systemRoot_;
            sources.isOled = true;
            sources.pictureSettings = pictureSettings;
            if (hoursFresh) {
                sources.systemProperties = oledState->cachedSources.systemProperties;
                sources.panelController = oledState->cachedSources.panelController;
            } else {
                Json propertiesRequest = Json::object();
                Json propertyKeys = Json::array();
                propertyKeys.add(Json::text("panelUsageTime"));
                propertyKeys.add(Json::text("lastCompensationTimestamp"));
                propertiesRequest.set("keys", propertyKeys);
                LunaReply propertiesReply;
                if (waitForLuna(luna_, "com.webos.service.tv.systemproperty/getSystemProperties",
                                propertiesRequest, propertiesReply))
                    sources.systemProperties = propertiesReply.response;
                if (!service::javascriptTruthy(sources.systemProperties["panelUsageTime"])) {
                    Json request = Json::object();
                    request.set("subscribe", Json::flag(false));
                    LunaReply panelReply;
                    if (waitForLuna(luna_, "com.webos.service.panelcontroller/getPanelUsageTime",
                                    request, panelReply))
                        sources.panelController = panelReply.response;
                }
                // Only an answer is kept: a slow TV is asked again on the next read.
                if (service::javascriptTruthy(sources.systemProperties["panelUsageTime"]) ||
                    service::javascriptTruthy(sources.panelController["panelUsageTime"]))
                    oledState->hoursAt = now;
            }
            LunaReply displayReply;
            (void)waitForLuna(luna_, "com.webos.service.tv.display/getClearPanelNoiseStatus",
                              Json::object(), displayReply);
            sources.displayStatus = displayReply.response;
            LunaReply gsrReply;
            const bool gsrAnswered = waitForLuna(luna_, "com.webos.service.oledepl/getGlobalStressReduction",
                                                 Json::object(), gsrReply);
            if (gsrAnswered && gsrReply.response["returnValue"].boolean() &&
                gsrReply.response["enable"].isBoolean()) {
                Json protections = Json::object();
                protections.set("gsr", Json::flag(gsrReply.response["enable"].boolean()));
                protections.set("gsrStressCount", gsrReply.response["stressCount"].isNumber()
                    ? gsrReply.response["stressCount"] : Json());
                LunaReply tpcReply;
                // A reply that does not say enable is no answer: it must not read as off.
                protections.set("tpc", waitForLuna(luna_, "com.webos.service.oledepl/getTemporalPeakControl",
                                                   Json::object(), tpcReply) &&
                                       tpcReply.response["returnValue"].boolean() &&
                                       tpcReply.response["enable"].isBoolean()
                    ? Json::flag(tpcReply.response["enable"].boolean()) : Json());
                sources.liveProtections = protections;
            } else if (!gsrAnswered || gsrReply.response["returnValue"].boolean()) {
                // The TV was slow, or answered without a value (seen while a client starts): keep the last
                // reading, and say nothing is known when there is none, instead of reading it as off and
                // holding that for the 30 s of the cache.
                sources.liveProtections = oledState->cachedSources.liveProtections;
            } else {
                Json request = Json::object();
                Json keys = Json::array();
                keys.add(Json::text("OledTPC"));
                keys.add(Json::text("OledGSR"));
                request.set("keys", keys);
                LunaReply reply;
                if (waitForLuna(luna_, "com.webos.service.tv.systemproperty/getProperties", request, reply) &&
                    reply.response["returnValue"].boolean() && reply.response["OledTPC"].valid()) {
                    Json protections = Json::object();
                    protections.set("gsr", Json::flag(service::javascriptString(reply.response["OledGSR"]) == "true"));
                    protections.set("tpc", Json::flag(service::javascriptString(reply.response["OledTPC"]) == "true"));
                    protections.set("gsrStressCount", Json());
                    sources.liveProtections = protections;
                }
            }
            oledState->cachedSources = sources;
            oledState->cached = service::oledStatsObject(sources);
            oledState->cachedAt = std::chrono::steady_clock::now();
            oledState->writesSeen = writes;
            return Json::parse(oledState->cached.dump());
        };
        deps.hasMediaState = [this]() {
            return access(dataFilePath(dataRoot_, "media_seen").c_str(), F_OK) == 0;
        };
        deps.nowMs = []() {
            return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count());
        };
        deps.isoTime = [](long long ms) {
            const time_t seconds = static_cast<time_t>(ms / 1000);
            struct tm parts;
            gmtime_r(&seconds, &parts);
            char text[96];  // wide enough for any int, as the ARM compiler checks
            snprintf(text, sizeof(text), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", parts.tm_year + 1900,
                     parts.tm_mon + 1, parts.tm_mday, parts.tm_hour, parts.tm_min, parts.tm_sec,
                     static_cast<int>(ms % 1000));
            return std::string(text);
        };
        statsCollector_.reset(new StatsCollector(std::move(deps)));
    });
    return statsCollector_.get();
}

Json HttpFrontDoor::mqttDiscoveryInputs() const { return statsCollector()->discoveryInputs(); }

Json HttpFrontDoor::composeMqttTelemetry(const Json &system, const Json &extra) const {
    const Json stats = statsCollector()->collect(withStatsWindows(system, "publish"));
    if (!stats["ok"].boolean()) return Json();
    MqttPublishOptions options;
    options.lgRows = extra["rows"].isArray() ? extra["rows"] : Json::array();
    const Json systemOn = stateSubscriptions_ ? stateSubscriptions_->snapshot()["power"]["systemOn"] : Json();
    options.tvOff = systemOn.isBoolean() && !systemOn.boolean();

    const long long nowMs = static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    if (historyRecorder_) {
        // The TV's UTC offset, from the local time and UTC it reports together,
        // read hourly as daylight saving changes it.
        bool due;
        {
            std::lock_guard<std::mutex> lock(utcOffsetMutex_);
            due = !utcOffsetReadAt_ || nowMs - utcOffsetReadAt_ > 3600000;
            if (due) utcOffsetReadAt_ = nowMs;
        }
        if (due) {
            LunaReply time;
            const Json local = waitForLuna(luna_, "com.webos.service.systemservice/time/getSystemTime",
                                           Json::object(), time) ? time.response["localtime"] : Json();
            if (local.isObject() && time.response["utc"].isNumber()) {
                struct tm parts = {};
                parts.tm_year = static_cast<int>(local["year"].number()) - 1900;
                parts.tm_mon = static_cast<int>(local["month"].number()) - 1;
                parts.tm_mday = static_cast<int>(local["day"].number());
                parts.tm_hour = static_cast<int>(local["hour"].number());
                parts.tm_min = static_cast<int>(local["minute"].number());
                parts.tm_sec = static_cast<int>(local["second"].number());
                const double offset = (static_cast<double>(timegm(&parts)) - time.response["utc"].number()) / 60;
                std::lock_guard<std::mutex> lock(utcOffsetMutex_);
                // To the quarter hour, the finest any time zone uses.
                utcOffsetMinutes_ = static_cast<int>(std::floor(offset / 15 + 0.5)) * 15;
            }
        }
        int offsetMinutes;
        {
            std::lock_guard<std::mutex> lock(utcOffsetMutex_);
            offsetMinutes = utcOffsetMinutes_;
        }
        options.watch = historyRecorder_->summary(nowMs, offsetMinutes);
    }

    const Json capture = piccapStatus()->read();
    if (capture.isObject()) {
        Json state = Json::object();
        state.set("isRunning", capture["running"]);
        options.piccapState = state;
    }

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

service::PiccapStatus *HttpFrontDoor::piccapStatus() const {
    std::call_once(piccapStatusOnce_, [this]() {
        piccapStatus_.reset(new service::PiccapStatus(
            systemRoot_,
            [this](Json &reply, std::string &raw) {
                LunaReply answer;
                const bool answered = waitForLuna(
                    luna_, "org.webosbrew.piccap.service/status", Json::object(), answer);
                reply = answered ? answer.response : Json();
                raw = answer.raw;
                return answered;
            },
            []() {
                return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count());
            }));
    });
    return piccapStatus_.get();
}

namespace {
} // namespace

namespace {
} // namespace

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
    if (!config_.allowControl)
        return;
    std::lock_guard<std::mutex> lock(heldSettingsMutex_);
    JsonFile stateFile(dataFilePath(dataRoot_, "lgsettings-held.json"));
    const JsonFileResult loaded = stateFile.load();
    if (!loaded.found || !loaded.value.isObject())
        return;
    const CommandPolicyContext context = controlPolicyContext(config_);
    for (const std::string &id : loaded.value.keys()) {
        service::LgHeldSetting held;
        if (!service::lgHeldSetting(id, held))
            continue;
        Json keys = Json::array();
        keys.add(Json::text(held.key));
        Json readRequest = Json::object();
        readRequest.set("category", Json::text(held.category));
        readRequest.set("keys", keys);
        LunaReply current;
        if (!waitForLuna(luna_, "com.webos.service.settings/getSystemSettings", readRequest,
                         current))
            continue;
        const Json now = current.response["settings"][held.key];
        if (!now.valid() || now.dump() == held.off.dump())
            continue;
        Json settings = Json::object();
        settings.set(held.key, held.off);
        Json writeRequest = Json::object();
        writeRequest.set("category", Json::text(held.category));
        writeRequest.set("settings", settings);
        LunaReply written;
        const bool ok = waitForCommandPolicyLuna(
            luna_, commandPolicy_, context, "control.lg-setting",
            "com.webos.service.settings/setSystemSettings", writeRequest, "system-settings",
            false, written) && written.response["returnValue"].boolean();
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
        std::chrono::milliseconds(environmentNumber("TVWEB_HELD_SETTINGS_DELAY_MS", 60000)),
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

namespace {
} // namespace

std::string HttpFrontDoor::tvModelName() const {
    const Json configured = currentConfigDocument()["device"]["model"];
    if (service::javascriptTruthy(configured)) return service::javascriptString(configured);
    std::lock_guard<std::mutex> lock(tvModelMutex_);
    if (!tvModel_.empty()) return tvModel_;
    Json request = Json::object();
    Json keys = Json::array();
    keys.add(Json::text("modelName"));
    request.set("keys", keys);
    LunaReply reply;
    if (waitForLuna(luna_, "com.webos.service.tv.systemproperty/getSystemProperties",
                    request, reply) &&
        service::javascriptTruthy(reply.response["modelName"])) {
        const std::string model = service::javascriptString(reply.response["modelName"]);
        if (model != "webOS TV") tvModel_ = model;
    }
    return tvModel_;
}

bool HttpFrontDoor::collectSettingsContext(Json &context, std::string &error,
                                           bool withStatus) const {
    error.clear();
    const Json document = currentConfigDocument();
    context = Json::object();
    context.set("categories", haEntityCategories());
    context.set("entityCatalogue", haEntityCatalogue());
    const std::string display = displayVersion();
    if (!display.empty()) context.set("displayVersion", Json::text(display));

    if (!withStatus) return true;   // a backup has no use for the bridge's standing
    // With the daemon owning the bridge and MQTT not switched on there is no client
    // to ask and nothing in Node to ask either: the bridge stands as disabled.
    const char *mqttProduction = std::getenv("TVWEB_NATIVE_MQTT_PRODUCTION");
    const bool mqttIdle = mqttProduction && std::string(mqttProduction) == "1" &&
                          !(document["mqtt"]["enabled"].isBoolean() &&
                            document["mqtt"]["enabled"].boolean());
    if (mqttStatus_ || mqttIdle || nodeFreeStart()) {
        const Json mqtt = document["mqtt"];
        // With MQTT unset and no Node to ask, the bridge stands as Node reports it off.
        static const long long startedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        Json standing;
        if (mqttStatus_) {
            standing = mqttStatus_();
        } else {
            standing = Json::object();
            standing.set("state", Json::text("disabled"));
            standing.set("detail", Json::text(
                mqtt["enabled"].isBoolean() && mqtt["enabled"].boolean() &&
                mqtt["host"].string().empty() ? "no broker address set" : ""));
            standing.set("sinceMs", Json::numeric(static_cast<double>(startedMs)));
        }
        const bool tls = mqtt["tls"].isBoolean() && mqtt["tls"].boolean();
        const int port = mqtt["port"].isNumber() ? static_cast<int>(mqtt["port"].number())
                                                 : (tls ? 8883 : 1883);
        const long long nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        Json status = Json::object();
        status.set("state", standing["state"]);
        status.set("broker", Json::text(mqtt["host"].string().empty() ? std::string()
            : mqtt["host"].string() + ":" + std::to_string(port)));
        status.set("tls", Json::flag(tls));
        status.set("detail", standing["detail"]);
        status.set("forMs", Json::numeric(static_cast<double>(
            nowMs - static_cast<long long>(standing["sinceMs"].number(static_cast<double>(nowMs))))));
        const double lastPublish = standing["lastPublishMs"].number(0);
        status.set("lastPublishMs", lastPublish > 0
            ? Json::numeric(static_cast<double>(nowMs) - lastPublish) : Json());
        const double latency = standing["latencyMs"].number(-1);
        status.set("latencyMs", latency > 0 ? Json::numeric(latency) : Json());
        context.set("status", status);
        return true;
    }
    // MQTT still belongs to Node: take its standing, as before.
    Json fromNode;
    if (proxy_.requestNodeSettingsContext(fromNode, error) && fromNode["status"].isObject()) {
        context.set("status", fromNode["status"]);
        return true;
    }
    return false;
}

void HttpFrontDoor::invalidateOledCareCache() const {
    std::lock_guard<std::mutex> lock(oledCareCacheMutex_);
    oledCareCacheValid_ = false;
    oledCareCache_ = Json();
}

void HttpFrontDoor::sendOledCare(HttpExchange &exchange) const {
    std::lock_guard<std::mutex> commandLock(oledControlMutex_);
    const auto now = std::chrono::steady_clock::now();
    std::unique_lock<std::mutex> settingsReadLock(systemSettingsControlMutex_);
    {
        std::lock_guard<std::mutex> cacheLock(oledCareCacheMutex_);
        if (oledCareCacheValid_ &&
            now - oledCareCachedAt_ <
                std::chrono::seconds(environmentNumber("TVWEB_OLED_CACHE_SECONDS", 30))) {
            sendMetricsJson(exchange, oledCareCache_.dump());
            return;
        }
    }
    settingsReadLock.unlock();

    service::OledCareSources sources;
    sources.systemRoot = systemRoot_;
    sources.writable = config_.allowControl;
    std::unique_lock<std::mutex> pictureSettingsLock;

    const Json configuredPanel = service::javascriptTruthy(config_.document["panel"])
        ? config_.document["panel"] : config_.document["device"]["panel"];
    if (service::javascriptTruthy(configuredPanel)) {
        sources.isOled = service::oledModel(
            service::javascriptString(configuredPanel));
    } else if (service::hasOledPanelTypeMarker(systemRoot_)) {
        sources.isOled = true;
    } else {
        Json modelRequest = Json::object();
        Json modelKeys = Json::array();
        modelKeys.add(Json::text("modelName"));
        modelRequest.set("keys", modelKeys);
        LunaReply modelReply;
        const bool modelAnswered = waitForLuna(
            luna_, "com.webos.service.tv.systemproperty/getSystemProperties",
            modelRequest, modelReply);
        std::string model = service::javascriptString(
            modelReply.response["modelName"]);
        if (!service::javascriptTruthy(modelReply.response["modelName"]))
            model.clear();
        if (model == "webOS TV")
            model.clear();
        const Json configuredModel = config_.document["device"]["model"];
        if (model.empty() && service::javascriptTruthy(configuredModel))
            model = service::javascriptString(configuredModel);
        if (model.empty() && (!modelAnswered ||
                              !modelReply.response["returnValue"].boolean())) {
            // The legacy detector retries a lost answer before deciding the
            // panel is LCD. Let Node retain that retry behavior in this case;
            // with no Node the records alone decide, and the answer is not kept long.
            if (!nodeFreeStart()) {
                (void)proxy_.forward(exchange);
                return;
            }
        }
        sources.isOled = service::oledModel(model) ||
                         service::hasOledPanelRecords(systemRoot_);
    }

    if (sources.isOled) {
        Json propertiesRequest = Json::object();
        Json propertyKeys = Json::array();
        propertyKeys.add(Json::text("panelUsageTime"));
        propertyKeys.add(Json::text("lastCompensationTimestamp"));
        propertiesRequest.set("keys", propertyKeys);
        LunaReply propertiesReply;
        if (waitForLuna(
                luna_, "com.webos.service.tv.systemproperty/getSystemProperties",
                propertiesRequest, propertiesReply))
            sources.systemProperties = propertiesReply.response;

        const Json usage = sources.systemProperties["panelUsageTime"];
        if (!service::javascriptTruthy(usage)) {
            // `subscribe` is mandatory: webOS 10.3.2 answers {} with "Missing
            // mandatory field: 'subscribe'" and the hours fall back to a file.
            Json panelRequest = Json::object();
            panelRequest.set("subscribe", Json::flag(false));
            LunaReply panelReply;
            if (waitForLuna(
                    luna_, "com.webos.service.panelcontroller/getPanelUsageTime",
                    panelRequest, panelReply))
                sources.panelController = panelReply.response;
        }

        LunaReply displayReply;
        (void)waitForLuna(
            luna_, "com.webos.service.tv.display/getClearPanelNoiseStatus",
            Json::object(), displayReply);
        sources.displayStatus = displayReply.response;

        LunaReply gsrReply;
        const bool gsrAnswered = waitForLuna(luna_, "com.webos.service.oledepl/getGlobalStressReduction",
                                             Json::object(), gsrReply);
        if (gsrAnswered && gsrReply.response["returnValue"].boolean() &&
            gsrReply.response["enable"].isBoolean()) {
            sources.serviceControls = true;
            Json protections = Json::object();
            protections.set("gsr", Json::flag(gsrReply.response["enable"].boolean()));
            protections.set("gsrStressCount",
                gsrReply.response["stressCount"].isNumber()
                    ? gsrReply.response["stressCount"] : Json());
            LunaReply tpcReply;
            // A reply that does not say enable is no answer: it must not read as off.
            if (waitForLuna(
                    luna_, "com.webos.service.oledepl/getTemporalPeakControl",
                    Json::object(), tpcReply) &&
                tpcReply.response["returnValue"].boolean() &&
                tpcReply.response["enable"].isBoolean())
                protections.set("tpc", Json::flag(tpcReply.response["enable"].boolean()));
            else
                protections.set("tpc", Json());
            // LG's service answers "off" for a moment when an app starts (one 2 s sample in a poll of
            // the B3, then "on" again) and the reading was held for the 30 s of the cache, so a change
            // from the last reading is asked again, up to three times 1.5 s apart, and kept only if it
            // lasts. A change the owner made here has no last reading to differ from: a write clears it.
            Json lastReading;
            {
                std::lock_guard<std::mutex> cacheLock(oledCareCacheMutex_);
                lastReading = oledCareCache_;
            }
            const auto differs = [&lastReading](const Json &reading) {
                for (const char *key : {"gsr", "tpc"})
                    if (lastReading[key].isBoolean() && reading[key].isBoolean() &&
                        lastReading[key].boolean() != reading[key].boolean())
                        return true;
                return false;
            };
            for (int again = 0; again < 3 && lastReading.isObject() && differs(protections); ++again) {
                std::this_thread::sleep_for(std::chrono::milliseconds(
                    environmentNumber("TVWEB_OLED_CONFIRM_MS", 1500)));
                LunaReply confirmGsr, confirmTpc;
                if (!(waitForLuna(luna_, "com.webos.service.oledepl/getGlobalStressReduction",
                                  Json::object(), confirmGsr) &&
                      confirmGsr.response["returnValue"].boolean() &&
                      confirmGsr.response["enable"].isBoolean()))
                    break;
                Json next = Json::object();
                next.set("gsr", Json::flag(confirmGsr.response["enable"].boolean()));
                next.set("gsrStressCount", confirmGsr.response["stressCount"].isNumber()
                    ? confirmGsr.response["stressCount"] : Json());
                next.set("tpc", waitForLuna(luna_, "com.webos.service.oledepl/getTemporalPeakControl",
                                            Json::object(), confirmTpc) &&
                                    confirmTpc.response["returnValue"].boolean() &&
                                    confirmTpc.response["enable"].isBoolean()
                    ? Json::flag(confirmTpc.response["enable"].boolean()) : Json());
                protections = next;
            }
            sources.liveProtections = protections;
        } else if (!gsrAnswered || gsrReply.response["returnValue"].boolean()) {
            // The TV was slow, or answered without a value (seen while a client starts, and the
            // wrong reading was then held for the 30 s of the cache, long enough for a sweep of
            // the TV's own screen to turn the real protection off): keep the last reading, and
            // say nothing is known when there is none.
            Json previous;
            {
                std::lock_guard<std::mutex> cacheLock(oledCareCacheMutex_);
                previous = oledCareCache_;
            }
            sources.serviceControls = gsrAnswered || previous["serviceControls"].boolean();
            if (previous.isObject()) {
                Json protections = Json::object();
                protections.set("gsr", previous["gsr"].isBoolean() ? previous["gsr"] : Json());
                protections.set("tpc", previous["tpc"].isBoolean() ? previous["tpc"] : Json());
                protections.set("gsrStressCount", previous["gsrStressCount"]);
                sources.liveProtections = protections;
            } else {
                Json protections = Json::object();
                protections.set("gsr", Json());
                protections.set("tpc", Json());
                protections.set("gsrStressCount", Json());
                sources.liveProtections = protections;
            }
        } else {
            Json syspropRequest = Json::object();
            Json syspropKeys = Json::array();
            syspropKeys.add(Json::text("OledTPC"));
            syspropKeys.add(Json::text("OledGSR"));
            syspropRequest.set("keys", syspropKeys);
            LunaReply syspropReply;
            if (waitForLuna(
                    luna_, "com.webos.service.tv.systemproperty/getProperties",
                    syspropRequest, syspropReply) &&
                syspropReply.response["returnValue"].boolean() &&
                syspropReply.response["OledTPC"].valid()) {
                sources.serviceControls = true;
                Json protections = Json::object();
                protections.set("gsr", Json::flag(
                    service::javascriptString(syspropReply.response["OledGSR"]) ==
                    "true"));
                protections.set("tpc", Json::flag(
                    service::javascriptString(syspropReply.response["OledTPC"]) ==
                    "true"));
                protections.set("gsrStressCount", Json());
                sources.liveProtections = protections;
            }
        }

        Json pictureRequest = Json::object();
        pictureRequest.set("category", Json::text("picture"));
        Json pictureKeys = Json::array();
        pictureKeys.add(Json::text("screenShift"));
        pictureKeys.add(Json::text("logoLuminanceAdjust"));
        pictureRequest.set("keys", pictureKeys);
        LunaReply pictureReply;
        pictureSettingsLock =
            std::unique_lock<std::mutex>(systemSettingsControlMutex_);
        if (waitForLuna(
                luna_, "com.webos.service.settings/getSystemSettings",
                pictureRequest, pictureReply))
            sources.pictureSettings = pictureReply.response["settings"];
    }

    Json response = service::oledCareResponse(sources);
    {
        std::lock_guard<std::mutex> cacheLock(oledCareCacheMutex_);
        oledCareCache_ = response;
        oledCareCacheValid_ = true;
        oledCareCachedAt_ = std::chrono::steady_clock::now();
    }
    if (pictureSettingsLock.owns_lock())
        pictureSettingsLock.unlock();
    sendMetricsJson(exchange, response.dump());
}

void HttpFrontDoor::invalidatePrivacyCache() const {
    std::lock_guard<std::mutex> lock(privacyCacheMutex_);
    privacyCacheValid_ = false;
    privacyCache_ = Json();
}

void HttpFrontDoor::sendPrivacyProjection(HttpExchange &exchange) const {
    const auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(privacyCacheMutex_);
        if (privacyCacheValid_ &&
            now - privacyCachedAt_ < std::chrono::seconds(20)) {
            sendMetricsJson(exchange, privacyCache_.dump());
            return;
        }
    }

    const auto systemPath = [this](const std::string &absolutePath) {
        std::string root = systemRoot_.empty() ? "/" : systemRoot_;
        while (root.size() > 1 && root[root.size() - 1] == '/') root.pop_back();
        return root == "/" ? root + absolutePath.substr(1) : root + absolutePath;
    };
    const auto readFile = [](const std::string &path) {
        std::ifstream input(path.c_str(), std::ios::in | std::ios::binary);
        if (!input) return std::string();
        std::ostringstream contents;
        contents << input.rdbuf();
        return contents.str();
    };
    const auto lunaRead = [this](const std::string &uri, const Json &payload) {
        LunaReply reply;
        if (waitForLuna(luna_, uri, payload, reply)) return reply.response;
        return Json();
    };

    std::set<std::string> commands;
    for (const std::string &command : service::privacyProcessFirstArguments(procRoot_))
        commands.insert(command);
    const auto commandRunning = [&commands](const std::string &name) {
        return commands.find(name) != commands.end() ||
            commands.find("/usr/sbin/" + name) != commands.end();
    };

    const Json disabled = Json::parse(readFile(
        (dataRoot_.empty() ? std::string("/var/lib/cleantv") : dataRoot_) +
        "/disabled_services.json"));
    const auto isDisabled = [&disabled](const std::string &name) {
        if (!disabled.isArray()) return false;
        for (const Json &item : disabled.items())
            if (item.isString() && item.string() == name) return true;
        return false;
    };
    const bool hasSystemctl = access(systemPath("/bin/systemctl").c_str(), F_OK) == 0 ||
        access(systemPath("/usr/bin/systemctl").c_str(), F_OK) == 0;
    const bool hasInitctl = access(systemPath("/sbin/initctl").c_str(), F_OK) == 0 ||
        access(systemPath("/usr/sbin/initctl").c_str(), F_OK) == 0;
    const auto unitExists = [&systemPath](const std::string &unit) {
        const std::string paths[] = {
            "/etc/systemd/system/" + unit, "/lib/systemd/system/" + unit,
            "/usr/lib/systemd/system/" + unit
        };
        for (const std::string &path : paths)
            if (access(systemPath(path).c_str(), F_OK) == 0) return true;
        return false;
    };
    const auto serviceAvailable = [&](const std::string &name) {
        if (name == "admanager")
            return access(systemPath("/usr/sbin/admanager").c_str(), F_OK) == 0;
        if (name != "uploadd" && name != "rdxd") return false;
        const std::string unit = name + ".service";
        if (hasSystemctl && unitExists(unit)) return true;
        return hasInitctl &&
            access(systemPath("/etc/init/" + name + ".conf").c_str(), F_OK) == 0;
    };
    struct PrivacyDaemon {
        const char *name;
        const char *labelKey; // each text beside its say::msg() key, for scripts/check-strings.py
        const char *label;
        const char *detailKey;
        const char *detail;
        bool onDemand;
    };
    const PrivacyDaemon privacyDaemons[] = {
        {"acr2", "srv.daemon.acr2", "Content recognition service",
         "srv.daemon.acr2.detail", "Identifies what is on screen", true},
        {"admanager", "srv.daemon.admanager", "Advertising service",
         "srv.daemon.admanager.detail", "Fetches and displays ads on the TV", true},
        {"uploadd", "srv.daemon.uploadd", "Diagnostics uploader",
         "srv.daemon.uploadd.detail", "Sends diagnostic data to LG", false},
        {"rdxd", "srv.daemon.rdxd", "Diagnostics collector",
         "srv.daemon.rdxd.detail", "Gathers crash and diagnostic reports", false}
    };
    Json daemonRows = Json::array();
    for (const PrivacyDaemon &definition : privacyDaemons) {
        const std::string name = definition.name;
        Json row = Json::object();
        row.set("name", Json::text(name));
        row.set("label", Json::text(say::msg(definition.labelKey, definition.label)));
        row.set("detail", Json::text(say::msg(definition.detailKey, definition.detail)));
        row.set("running", Json::flag(commandRunning(name)));
        row.set("onDemand", Json::flag(definition.onDemand));
        // A service the bus starts on demand is not offered a stop: asked about
        // again, it would be started again.
        row.set("stoppable", Json::flag(!definition.onDemand && serviceAvailable(name)));
        row.set("heldDown", Json::flag(isDisabled(name)));
        daemonRows.add(row);
    }

    Json flags = Json::parse(readFile(systemPath("/var/luna/preferences/eula")));
    // Node reads every "xxxAllowed" flag in the file wherever it sits; on a TV
    // (a B3 on webOS 10.3.2) they are under eulaStatus, beside the agreement list.
    if (flags.isObject() && flags["eulaStatus"].isObject()) flags = flags["eulaStatus"];
    const Json licenseMapping = Json::parse(
        readFile(systemPath("/var/palm/license/eulaInfoNetwork.json")));
    Json documentRequest = Json::object();
    Json documentKeys = Json::array();
    documentKeys.add(Json::text("eulaInfoNetwork"));
    documentRequest.set("keys", documentKeys);
    const Json documentReply = lunaRead(
        "com.webos.settingsservice/getSystemSettings", documentRequest);
    const Json documents = documentReply["settings"]["eulaInfoNetwork"];
    const Json consentProjection = service::privacyConsentReadProjection(
        flags.isObject() ? flags : Json::object(), licenseMapping, documents);

    Json response = Json::object();
    response.set("ok", Json::flag(true));
    response.set("consent", Json());
    if (flags.isObject()) {
        Json consent = Json::object();
        consent.set("known", consentProjection["known"]);
        consent.set("other", consentProjection["other"]);
        response.set("consent", consent);
    }
    response.set("consentWritable", Json::flag(config_.allowControl));
    response.set("consentGroups", consentProjection["groups"]);
    response.set("tvUpdates", Json::object());
    Json tvUpdates = Json::object();

    service::AdBlockStore fallbackStore(dataRoot_, systemRoot_);
    const service::AdBlockStore &adBlockStore = adBlockManager_
        ? adBlockManager_->store() : fallbackStore;
    const bool sdpGraceActive = adBlockManager_
        ? adBlockManager_->sdpGraceActive() : true;
    response.set("adblock", adBlockStore.privacyState(sdpGraceActive));
    tvUpdates.set("blocked", Json::flag(adBlockStore.tvUpdatesBlocked()));
    response.set("tvUpdates", tvUpdates);
    response.set("daemons", daemonRows);

    const bool acrIdle = service::privacyServiceWouldStart(
        systemRoot_, procRoot_, "com.webos.service.acr");
    const bool adIdle = service::privacyServiceWouldStart(
        systemRoot_, procRoot_, "com.webos.service.admanager");
    const auto askIfRunning = [&lunaRead](bool idle, const std::string &uri) {
        return idle ? Json() : lunaRead(uri, Json::object());
    };
    const Json acrStatus = askIfRunning(acrIdle,
        "com.webos.service.acr/getACRSolutionStatus");
    const Json captureStatus = askIfRunning(acrIdle,
        "com.webos.service.acr/getVideoCaptureStatus");
    Json acr = Json::object();
    acr.set("label", Json::text(say::msg("srv.consent.acrAllowed", "Screen content recognition")));
    acr.set("detail", Json::text(say::msg("srv.privacy.acr.detail", "LG’s ACR captures what is on screen, from apps and HDMI alike, to work out what you watch and target ads at you.")));
    acr.set("active", Json::flag(service::javascriptTruthy(
        acrStatus["ACRSolutionStatus"])));
    bool acrRunning = false;
    for (const Json &daemon : daemonRows.items())
        if (daemon["name"].string() == "acr2") acrRunning = daemon["running"].boolean();
    acr.set("running", Json::flag(acrRunning));
    if (acrIdle) acr.set("stopped", Json::flag(true));
    const Json captureState = captureStatus["status"];
    acr.set("capturing", Json::flag(service::javascriptTruthy(captureState) &&
                                    captureState.string() != "stopped"));
    acr.set("captureState", Json::text(acrIdle ? "stopped"
        : service::javascriptTruthy(captureState) ? service::javascriptString(captureState)
                                                   : "unknown"));

    std::string acrBinary = readFile(systemPath("/usr/sbin/acr2"));
    std::vector<std::string> acrKeys;
    for (const std::string key : {"acrAllowed", "acrOnAllowed"})
        if (acrBinary.find(key) != std::string::npos) acrKeys.push_back(key);
    if (acrKeys.empty()) acrKeys.push_back("acrAllowed");
    Json acrConsents = Json::array();
    const Json consentRows[] = {consentProjection["known"], consentProjection["other"]};
    for (const std::string &key : acrKeys) {
        for (const Json &row : consentRows) {
            for (const Json &flag : row.items()) {
                if (flag["key"].string() != key) continue;
                Json entry = Json::object();
                entry.set("key", Json::text(key));
                entry.set("label", flag["label"].isString()
                    ? flag["label"] : Json::text(key));
                entry.set("on", Json::flag(flag["enabled"].boolean()));
                acrConsents.add(entry);
            }
        }
    }
    acr.set("consents", acrConsents);
    Json livePlusRequest = Json::object();
    livePlusRequest.set("category", Json::text("option"));
    Json livePlusKeys = Json::array();
    livePlusKeys.add(Json::text("livePlus"));
    livePlusRequest.set("keys", livePlusKeys);
    const Json livePlusReply = lunaRead(
        "com.webos.settingsservice/getSystemSettings", livePlusRequest);
    const Json livePlusValue = livePlusReply["settings"]["livePlus"];
    const bool livePlusKnown = livePlusValue.valid();
    std::string livePlusText = service::javascriptString(livePlusValue);
    std::transform(livePlusText.begin(), livePlusText.end(), livePlusText.begin(),
                   [](unsigned char character) {
                       return static_cast<char>(std::tolower(character));
                   });
    acr.set("livePlus", livePlusKnown ? Json::flag(livePlusText == "on") : Json());
    bool consentOn = livePlusKnown && livePlusText == "on";
    for (const Json &entry : acrConsents.items())
        if (entry["on"].boolean()) consentOn = true;
    acr.set("consentOn", Json::flag(consentOn));
    response.set("acr", acr);

    const Json adStatus = askIfRunning(adIdle,
        "com.webos.service.admanager/getAdid");
    const bool adAvailable = !(adStatus["returnValue"].isBoolean() &&
                               !adStatus["returnValue"].boolean()) &&
                             adStatus.has("IFA");
    const Json adId = adStatus["IFA"];
    const Json adLmt = adStatus["LMT"];
    std::string adLmtText = service::javascriptString(adLmt);
    std::transform(adLmtText.begin(), adLmtText.end(), adLmtText.begin(),
                   [](unsigned char character) {
                       return static_cast<char>(std::tolower(character));
                   });
    Json advertisingId = Json::object();
    advertisingId.set("available", Json::flag(adAvailable));
    advertisingId.set("label", Json::text(say::msg("srv.privacy.adid", "Advertising identifier")));
    advertisingId.set("detail", Json::text(say::msg("srv.privacy.adid.detail", "A unique ID your TV hands to advertisers so they can target ads at you. Resetting it breaks the link to your past activity.")));
    advertisingId.set("present", Json::flag(service::javascriptTruthy(adId)));
    advertisingId.set("limitTracking", Json::flag(adLmtText == "on"));
    advertisingId.set("lmtKnown", Json::flag(adAvailable));
    advertisingId.set("limitTrackingLabel", Json::text(say::msg("srv.privacy.lmt", "Limit ad tracking")));
    advertisingId.set("limitTrackingDetail", Json::text(say::msg("srv.privacy.lmt.detail", "When on, apps are asked not to use this ID to profile you.")));
    if (adIdle) {
        advertisingId.set("stopped", Json::flag(true));
        Json lmtRequest = Json::object();
        lmtRequest.set("category", Json::text("general"));
        Json lmtKeys = Json::array();
        lmtKeys.add(Json::text("lmt"));
        lmtRequest.set("keys", lmtKeys);
        const Json lmtReply = lunaRead(
            "com.webos.settingsservice/getSystemSettings", lmtRequest);
        const Json lmtValue = lmtReply["settings"]["lmt"];
        if (lmtValue.valid()) {
            std::string setting = service::javascriptString(lmtValue);
            std::transform(setting.begin(), setting.end(), setting.begin(),
                           [](unsigned char character) {
                               return static_cast<char>(std::tolower(character));
                           });
            advertisingId.set("limitTracking", Json::flag(setting == "on"));
            advertisingId.set("lmtKnown", Json::flag(true));
        }
    }
    response.set("advertisingId", advertisingId);

    const Json configReply = lunaRead("com.webos.service.config/getConfigs", [] {
        Json request = Json::object();
        Json names = Json::array();
        names.add(Json::text("tv.model.supportFarFieldVoice"));
        request.set("configNames", names);
        return request;
    }());
    const std::string voiceSupport = configReply["configs"][
        "tv.model.supportFarFieldVoice"].string();
    if (voiceSupport == "on with switch" &&
        !service::privacyServiceWouldStart(
            systemRoot_, procRoot_, "com.webos.service.voiceinput.sound")) {
        const Json micStatus = lunaRead(
            "com.webos.service.voiceinput.sound/getMicSwitchStatus", Json::object());
        const std::string status = micStatus["micSwitchStatus"].string();
        if (status == "high" || status == "low") {
            Json microphone = Json::object();
            microphone.set("label", Json::text(say::msg("srv.privacy.mic", "Microphone switch")));
            microphone.set("detail", Json::text(say::msg("srv.privacy.mic.detail", "The switch on the TV itself. With it off, the TV’s hands-free voice stops listening.")));
            microphone.set("on", Json::flag(status == "high"));
            response.set("microphone", microphone);
        }
    }

    const std::vector<std::string> lgSections = {"promotions", "uploads"};
    const Json settingsData = collectLgSettingsData(lgSections);
    const Json settingsResponse = service::lgSettingsResponse(
        lgSections, settingsData["settings"], settingsData["descriptions"],
        settingsData["dimensions"], Json::object());
    response.set("lgSettings", settingsResponse["rows"]);
    response.set("simple", service::privacySimpleSummary(response));
    {
        std::lock_guard<std::mutex> lock(privacyCacheMutex_);
        privacyCache_ = response;
        privacyCacheValid_ = true;
        privacyCachedAt_ = std::chrono::steady_clock::now();
    }
    sendMetricsJson(exchange, response.dump());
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
    sendMetricsJson(exchange, response.dump());
}

void HttpFrontDoor::sendUpdateBlock(HttpExchange &exchange) const {
    if (!updateBlocker_) {
        sendMetricsJson(exchange, "{\"available\":false}");
        return;
    }
    Json status = updateBlocker_->status();
    // Empty until the check at start has run.
    if (!status.has("blocked"))
        status.set("blocked", Json::flag(updateBlocker_->blocked()));
    status.set("available", Json::flag(true));
    status.set("writable", Json::flag(config_.allowControl));
    sendMetricsJson(exchange, status.dump());
}

// {"blocked": true|false} switches the block; {"check": true} runs the full
// check now rather than at the next 10 minute mark.
void HttpFrontDoor::setUpdateBlock(HttpExchange &exchange) const {
    if (rejectCrossSitePost(exchange))
        return;
    if (!config_.allowControl) {
        sendSetupError(exchange, 403, say::msg("srv.controlsOff", "controls disabled in config"));
        return;
    }
    if (!updateBlocker_) {
        sendSetupError(exchange, 503, "the update block is not running");
        return;
    }
    if (!exchange.setBodyLimit(1024)) {
        sendSetupError(exchange, 413, "request body too large", true);
        return;
    }
    std::string body;
    char buffer[256];
    for (;;) {
        const int count = exchange.readBody(buffer, sizeof(buffer));
        if (count == 0) break;
        if (count < 0) {
            sendSetupError(exchange, exchange.bodyLimitExceeded() ? 413 : 400,
                           exchange.bodyLimitExceeded() ? "request body too large"
                                                        : "invalid request body",
                           true);
            return;
        }
        body.append(buffer, static_cast<size_t>(count));
    }
    const Json payload = Json::parse(body);
    Json status;
    if (payload["blocked"].isBoolean()) {
        status = updateBlocker_->setBlocked(payload["blocked"].boolean());
    } else if (payload["check"].isBoolean() && payload["check"].boolean()) {
        status = updateBlocker_->check();
    } else {
        sendSetupError(exchange, 400, "blocked or check expected");
        return;
    }
    if (!status.isObject())
        status = Json::object();
    status.set("ok", Json::flag(true));
    status.set("available", Json::flag(true));
    status.set("writable", Json::flag(true));
    sendMetricsJson(exchange, status.dump());
}

void HttpFrontDoor::setNativeDevtools(HttpExchange &exchange) const {
    const HttpRequest &request = exchange.request();
    if (!loopbackRequest(request) || proxySecret_.empty() ||
        !tokenMatchesConstantTime(request.header("x-cleantv-proxy-secret"), proxySecret_) ||
        !request.header("x-cleantv-original-remote").empty()) {
        sendSetupError(exchange, 403, "native DevTools control required", true);
        return;
    }
    if (request.method != "POST") {
        sendSetupError(exchange, 405, "method not allowed");
        return;
    }
    if (!setupJsonContentType(request)) {
        sendSetupError(exchange, 415, "Content-Type must be application/json");
        return;
    }
    if (!devtoolsFirewall_ || !commandPolicy_) {
        sendSetupError(exchange, 503, "native DevTools firewall is unavailable");
        return;
    }
    if (!exchange.setBodyLimit(8192)) {
        sendSetupError(exchange, 413, "request body too large", true);
        return;
    }
    std::string body;
    char buffer[1024];
    for (;;) {
        const int count = exchange.readBody(buffer, sizeof(buffer));
        if (count == 0) break;
        if (count < 0) {
            sendSetupError(exchange, exchange.bodyLimitExceeded() ? 413 : 400,
                           exchange.bodyLimitExceeded() ? "request body too large"
                                                        : "invalid request body",
                           true);
            return;
        }
        body.append(buffer, static_cast<size_t>(count));
    }
    if (exceedsUtf16CodeUnitLimit(body, 8192)) {
        sendSetupError(exchange, 413, "request body too large", true);
        return;
    }
    const Json payload = Json::parse(body);
    if (!payload.isObject() || !payload["allowNetworkDebugger"].isBoolean()) {
        sendSetupError(exchange, 400, "allowNetworkDebugger boolean expected");
        return;
    }

    const bool allowed = payload["allowNetworkDebugger"].boolean();
    std::string configError;
    if (!ConfigStore(configPath_).setNetworkDebuggerAllowed(allowed, &configError)) {
        Json failure = Json::object();
        failure.set("ok", Json::flag(false));
        failure.set("handled", Json::flag(true));
        failure.set("persisted", Json::flag(false));
        failure.set("error", Json::text("could not save setting: " + configError));
        (void)exchange.respond(500,
                               {{"Content-Type", "application/json; charset=utf-8"},
                                {"Cache-Control", "no-store"},
                                {"X-Content-Type-Options", "nosniff"}},
                               failure.dump());
        return;
    }
    CommandPolicySpec localCommand;
    localCommand.action = "devtools-firewall";
    localCommand.uri = "native/devtools/firewall";
    localCommand.payload = payload;
    localCommand.timeout = std::chrono::milliseconds(25000);
    localCommand.requiresControl = false;
    localCommand.resource = "devtools-firewall";
    const CommandPolicyContext context = controlPolicyContext(config_);
    Json result = Json::object();
    LunaReply localReply;
    const CommandDecision decision = commandPolicy_->executeLocal(
        localCommand, context, false,
        [this, allowed, &result]() {
            result = devtoolsFirewall_->setNetworkAllowed(allowed);
            return result["ok"].isBoolean() && result["ok"].boolean();
        }, localReply);
    const bool succeeded = decision.kind == CommandDecisionKind::Allowed &&
        localReply.response["returnValue"].isBoolean() &&
        localReply.response["returnValue"].boolean();
    result.set("handled", Json::flag(true));
    result.set("persisted", Json::flag(true));
    if (!succeeded) {
        result = Json::object();
        result.set("ok", Json::flag(false));
        result.set("handled", Json::flag(true));
        result.set("persisted", Json::flag(true));
        result.set("error", Json::text(!localReply.error.empty() ? localReply.error
            : !decision.reason.empty() ? decision.reason
            : "could not update the DevTools firewall"));
    }
    const int status = succeeded ? 200
        : decision.kind == CommandDecisionKind::Allowed ? 500 : 503;
    (void)exchange.respond(status,
                           {{"Content-Type", "application/json; charset=utf-8"},
                            {"Cache-Control", "no-store"},
                            {"X-Content-Type-Options", "nosniff"}},
                           result.dump());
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
        const std::string target = rootedSystemPath(systemRoot_, program);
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
        const std::string jailRoot = rootedSystemPath(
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
            if (access(rootedSystemPath(systemRoot_, path).c_str(), F_OK) == 0)
                unitFile = true;
    }
    const std::string systemctl =
        service::backgroundSystemctlExecutable(systemRoot_);
    const std::string initctl =
        service::backgroundInitctlExecutable(systemRoot_);
    if (!systemctl.empty() && unitFile) {
        if (!disabled) {
            const std::string mask = rootedSystemPath(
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

    const std::string script = assetsRoot_ + "/early-service/install.sh";
    const std::string manifest = rootedSystemPath(
        systemRoot_, "/var/luna-service2-dev/manifests.d/com.webos.cleantv.boot.json");
    const std::string homeFlag = rootedSystemPath(
        systemRoot_, "/var/lib/cleantv/early-home");
    if (access(script.c_str(), R_OK) == 0) {
        const std::string shell = findSystemExecutable(
            systemRoot_, {"/bin/sh", "/usr/bin/sh"});
        const size_t slash = script.find_last_of('/');
        const std::string assetsDirectory = slash == std::string::npos
            ? std::string(".") : script.substr(0, slash);
        if (!disabledServices.empty() && access(manifest.c_str(), F_OK) != 0)
            (void)run(shell, {script, "install", assetsDirectory},
                      std::chrono::milliseconds(30000));
        else if (disabledServices.empty() && access(homeFlag.c_str(), F_OK) != 0 &&
                 access(manifest.c_str(), F_OK) == 0)
            (void)run(shell, {script, "remove"},
                      std::chrono::milliseconds(30000));
    }
    result.set("ok", Json::flag(true));
    result.set("id", Json::text(id));
    result.set("disabled", Json::flag(disabled));
    return true;
}

namespace {
} // namespace

void HttpFrontDoor::setBackgroundService(HttpExchange &exchange) const {
    const HttpRequest &request = exchange.request();
    if (!config_.allowControl) {
        sendSetupError(exchange, 403, say::msg("srv.controlsOff", "controls disabled in config"));
        return;
    }
    if (!setupJsonContentType(request)) {
        sendSetupError(exchange, 415, "Content-Type must be application/json");
        return;
    }
    if (rejectCrossSitePost(exchange)) return;
    if (!exchange.setBodyLimit(8192)) {
        sendSetupError(exchange, 413, "request body too large", true);
        return;
    }
    std::string body;
    char buffer[1024];
    for (;;) {
        const int count = exchange.readBody(buffer, sizeof(buffer));
        if (count == 0) break;
        if (count < 0) {
            sendSetupError(exchange, exchange.bodyLimitExceeded() ? 413 : 400,
                           exchange.bodyLimitExceeded() ? "request body too large"
                                                        : "invalid request body",
                           true);
            return;
        }
        body.append(buffer, static_cast<size_t>(count));
    }
    if (exceedsUtf16CodeUnitLimit(body, 8192)) {
        sendSetupError(exchange, 413, "request body too large", true);
        return;
    }
    const Json payload = Json::parse(body);
    if (!payload.isObject() || !payload["id"].isString() ||
        !payload["disabled"].isBoolean()) {
        sendSetupError(exchange, 400, "service id and disabled flag expected");
        return;
    }
    const std::string id = payload["id"].string();
    const bool disabled = payload["disabled"].boolean();
    service::BackgroundServiceInfo info;
    if (!service::backgroundServiceInfo(id, systemRoot_, info)) {
        Json failure = Json::object();
        failure.set("ok", Json::flag(false));
        failure.set("error", Json::text("Unknown service ID: " + id));
        (void)exchange.respond(400,
                              {{"Content-Type", "application/json; charset=utf-8"},
                               {"Cache-Control", "no-store"},
                               {"X-Content-Type-Options", "nosniff"}},
                              failure.dump());
        return;
    }
    if (!service::backgroundServicesSupported(systemRoot_)) {
        sendSetupError(exchange, 400,
                       say::msg("srv.service.unsupported", "Service management is not supported on this platform"));
        return;
    }
    if (!commandPolicy_) {
        sendSetupError(exchange, 503, "service policy is unavailable");
        return;
    }

    CommandPolicySpec localCommand;
    localCommand.action = "background-service-toggle";
    localCommand.uri = "native/services/toggle";
    localCommand.payload = Json::object();
    localCommand.payload.set("id", Json::text(id));
    localCommand.payload.set("disabled", Json::flag(disabled));
    localCommand.timeout = std::chrono::milliseconds(60000);
    localCommand.requiresControl = false;
    localCommand.resource = "background-services";
    const CommandPolicyContext context = controlPolicyContext(config_);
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
    (void)exchange.respond(status,
                           {{"Content-Type", "application/json; charset=utf-8"},
                            {"Cache-Control", "no-store"},
                            {"X-Content-Type-Options", "nosniff"}},
                           result.dump());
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
            const bool answered = waitForLuna(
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
            if (waitForLuna(luna_, "com.webos.service.settings/getSystemSettingDesc",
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

Json HttpFrontDoor::lgSettingsInputNames() const {
    {
        std::lock_guard<std::mutex> lock(inputNameCacheMutex_);
        if (inputNameCacheValid_ && inputNameCache_.keys().size() > 0 &&
            std::chrono::steady_clock::now() - inputNameCachedAt_ <
                std::chrono::seconds(60))
            return inputNameCache_;
    }

    LunaReply reply;
    if (waitForLuna(luna_, "com.webos.service.eim/getAllInputStatus",
                    Json::object(), reply) && reply.response["devices"].isArray() &&
        reply.response["devices"].size() > 0) {
        const Json scanned = service::lgSettingsInputNames(reply.response["devices"]);
        std::lock_guard<std::mutex> lock(inputNameCacheMutex_);
        Json merged = Json::object();
        for (const std::string &key : inputNameCache_.keys())
            merged.set(key, inputNameCache_[key]);
        for (const std::string &key : scanned.keys())
            merged.set(key, scanned[key]);
        inputNameCache_ = merged;
        inputNameCachedAt_ = std::chrono::steady_clock::now();
        inputNameCacheValid_ = true;
        return inputNameCache_;
    }
    std::lock_guard<std::mutex> lock(inputNameCacheMutex_);
    return inputNameCache_.isObject() ? inputNameCache_ : Json::object();
}

void HttpFrontDoor::sendLgSettings(HttpExchange &exchange) const {
    std::string selected;
    std::vector<std::string> sections;
    if (queryParameter(exchange.request().query, "section", selected))
        sections = splitCommaSeparated(selected);
    sections.erase(std::remove(sections.begin(), sections.end(), std::string()),
                   sections.end());
    const Json data = collectLgSettingsData(sections);
    Json response = service::lgSettingsResponse(
        sections, data["settings"], data["descriptions"], data["dimensions"],
        lgSettingsInputNames());
    sendMetricsJson(exchange, response.dump());
}

Json HttpFrontDoor::collectMqttLgSettings() const {
    const std::vector<std::string> sections = {
        "sound", "devices", "game", "promotions"
    };
    const Json data = collectLgSettingsData(sections);
    return service::lgSettingsResponse(
        sections, data["settings"], data["descriptions"], data["dimensions"],
        lgSettingsInputNames());
}

Json HttpFrontDoor::executeMqttControl(const Json &payload) const {
    const auto failure = [](const std::string &message) {
        Json result = Json::object();
        result.set("ok", Json::flag(false));
        result.set("error", Json::text(message));
        return result;
    };
    if (!config_.allowControl)
        return failure("controls disabled in config");
    if (!payload.isObject() || !payload["action"].isString() ||
        payload["action"].string().empty())
        return failure("control action is invalid");
    // Whatever routed it here, an MQTT command cannot install a release: the dashboard's
    // route asks for the token, the admin PIN and the owner's confirmation first.
    if (payload["action"].string() == "installRelease")
        return failure("installing a release is not done over MQTT");

    const std::string body = payload.dump();
    HttpRequest request;
    request.method = "POST";
    request.uri = "/api/control";
    request.version = "1.1";
    request.remoteAddress = "127.0.0.1";
    request.headers.push_back({"Host", "127.0.0.1"});
    request.contentLength = static_cast<long long>(body.size());
    request.headers.push_back({"Content-Type", "application/json"});
    HttpExchange exchange(std::move(request), body);
    setControl(exchange);
    // As handle() does for the dashboard's writes: this one does not pass through it.
    if (exchange.responseStatus() >= 200 && exchange.responseStatus() < 300)
        invalidateStatsAfterWrite();
    const Json result = Json::parse(exchange.responseBody());
    return result.isObject() ? result : failure(
        exchange.responseStarted() ? "control returned an invalid response"
                                   : "control did not return a response");
}

void HttpFrontDoor::invalidateLgSettingsCache() const {
    std::lock_guard<std::mutex> lock(lgSettingsCacheMutex_);
    lgSettingsCategoryCachedAt_.clear();
}

Json HttpFrontDoor::hdmiInputDevices() const {
    const auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(hdmiInputMutex_);
        if (hdmiInputScanComplete_ &&
            now - hdmiInputScannedAt_ < std::chrono::seconds(60))
            return hdmiInputDevices_;
    }

    LunaReply reply;
    if (waitForLuna(luna_, "com.webos.service.eim/getAllInputStatus",
                    Json::object(), reply) && reply.response["devices"].isArray()) {
        const Json devices = reply.response["devices"];
        bool hasHdmi = false;
        for (const Json &device : devices.items())
            if (names::hdmiKeyForPortId(device["id"].string()).isString())
                hasHdmi = true;
        if (hasHdmi) {
            std::lock_guard<std::mutex> lock(hdmiInputMutex_);
            hdmiInputDevices_ = devices;
            hdmiInputScannedAt_ = now;
            hdmiInputScanComplete_ = true;
            return hdmiInputDevices_;
        }
    }

    std::lock_guard<std::mutex> lock(hdmiInputMutex_);
    return hdmiInputDevices_;
}

void HttpFrontDoor::sendDashboardSettings(HttpExchange &exchange) const {
    // The MQTT connection status remains Node-owned. Entity and category
    // metadata are served from the native catalogue so the public settings
    // response no longer depends on Node for those definitions.
    Json context;
    std::string bridgeError;
    if (!collectSettingsContext(context, bridgeError)) {
        (void)proxy_.forward(exchange);
        return;
    }

    const Json mqtt = config_.document["mqtt"];
    const Json entities = mqtt["entities"];
    // These fields follow the legacy payload's JavaScript `||` defaults, so an
    // explicit 0/false/empty value falls back exactly as the dashboard expects.
    const auto jsOr = [](const Json &value, const Json &fallback) {
        return setupTruthy(value) ? value : fallback;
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
    settings.set("enabled", Json::flag(setupTruthy(mqtt["enabled"])));
    settings.set("host", jsOr(mqtt["host"], Json::text("")));
    settings.set("port", mqtt.isObject() && mqtt.has("port") ? mqtt["port"] : Json());
    settings.set("tls", Json::flag(setupTruthy(mqtt["tls"])));
    settings.set("tlsRejectUnauthorized",
                 Json::flag(!(rejectUnauthorized.isBoolean() &&
                              !rejectUnauthorized.boolean())));
    settings.set("username", jsOr(mqtt["username"], Json::text("")));
    // As in Node, only whether a password is set is exposed.
    settings.set("passwordSet", Json::flag(setupTruthy(mqtt["password"])));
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
    settings.set("categories", haEntityCategories());
    settings.set("entityCatalogue", haEntityCatalogue());

    // What the server calls the TV: the detected model once known, else config.json.
    const Json device = statsCollector()->deviceIdentity();

    Json payload = Json::object();
    payload.set("ok", Json::flag(true));
    payload.set("writable", Json::flag(config_.allowControl));
    payload.set("configFile", Json::text(configPath_));
    payload.set("iconServer", Json::flag(config_.document["iconServer"].isBoolean() &&
                                         config_.document["iconServer"].boolean()));
    payload.set("mqtt", settings);
    payload.set("device", device);
    payload.set("status", context["status"]);
    (void)exchange.respond(200,
                           {{"Content-Type", "application/json"},
                            {"Cache-Control", "no-store"},
                            {"X-Content-Type-Options", "nosniff"},
                            {"Referrer-Policy", "no-referrer"}},
                           payload.dump());
}

void HttpFrontDoor::setDashboardSettings(HttpExchange &exchange) const {
    const auto respond = [&exchange](int status, const Json &payload) {
        (void)exchange.respond(status,
                               {{"Content-Type", "application/json; charset=utf-8"},
                                {"Cache-Control", "no-store"},
                                {"X-Content-Type-Options", "nosniff"}},
                               payload.dump());
    };
    const auto fail = [&respond](int status, const std::string &error) {
        Json payload = Json::object();
        payload.set("ok", Json::flag(false));
        payload.set("error", Json::text(error));
        respond(status, payload);
    };
    const HttpRequest &request = exchange.request();
    if (request.method != "POST") {
        fail(405, "method not allowed");
        return;
    }
    if (!config_.allowControl) {
        fail(403, "controls disabled in config");
        return;
    }
    // Node checks the body type before the origin; the shared guard keeps that
    // order and the manifest's declared CSRF rule in one place.
    if (rejectCrossSitePost(exchange))
        return;
    // JSON containing 8,192 UTF-16 code units can use up to 32 KiB in UTF-8.
    if (!exchange.setBodyLimit(32768)) {
        sendSetupError(exchange, 413, "request body too large", true);
        return;
    }
    std::string body;
    char buffer[1024];
    for (;;) {
        const int count = exchange.readBody(buffer, sizeof(buffer));
        if (count == 0) break;
        if (count < 0) {
            sendSetupError(exchange, exchange.bodyLimitExceeded() ? 413 : 400,
                           exchange.bodyLimitExceeded() ? "request body too large"
                                                        : "invalid request body",
                           true);
            return;
        }
        body.append(buffer, static_cast<size_t>(count));
    }
    if (exceedsUtf16CodeUnitLimit(body, 8192)) {
        sendSetupError(exchange, 413, "request body too large", true);
        return;
    }
    const Json input = Json::parse(body);
    if (!input.valid()) {
        fail(400, "malformed JSON");
        return;
    }
    Json patch;
    std::vector<std::string> errors;
    if (!service::validateDashboardSettings(input, patch, errors)) {
        std::string combined;
        for (const std::string &error : errors) {
            if (!combined.empty()) combined += "; ";
            combined += error;
        }
        fail(400, combined);
        return;
    }

    int restartStatus = 0;
    std::string restartBody;
    std::string restartError;
    if (!proxy_.requestNodeRestart(true, restartStatus, restartBody, restartError)) {
        fail(502, restartError.empty() ? "could not check restart readiness" : restartError);
        return;
    }
    if (restartStatus != 200) {
        const Json response = Json::parse(restartBody);
        if (response.isObject()) {
            respond(restartStatus, response);
        } else {
            fail(502, "could not check restart readiness");
        }
        return;
    }

    std::string saveError;
    if (!ConfigStore(configPath_).writeDashboardSettings(patch, &saveError)) {
        fail(500, "could not write " + configPath_ + ": " + saveError);
        return;
    }
    if (logger_)
        logger_->info("config: dashboard settings saved to " + configPath_ +
                      "; restarting to apply");

    restartStatus = 0;
    restartBody.clear();
    restartError.clear();
    if (!proxy_.requestNodeRestart(false, restartStatus, restartBody, restartError) ||
        restartStatus < 200 || restartStatus >= 300 ||
        !Json::parse(restartBody)["ok"].boolean()) {
        fail(502, "settings saved but server restart failed" +
             (restartError.empty() ? std::string() : ": " + restartError));
        return;
    }
    Json response = Json::object();
    response.set("ok", Json::flag(true));
    response.set("restarting", Json::flag(true));
    respond(200, response);
}

void HttpFrontDoor::setControl(HttpExchange &exchange) const {
    if (!exchange.setBodyLimit(16384)) {
        sendSetupError(exchange, 413, "request body too large", true);
        return;
    }

    std::string body;
    char buffer[1024];
    for (;;) {
        const int count = exchange.readBody(buffer, sizeof(buffer));
        if (count == 0)
            break;
        if (count < 0) {
            sendSetupError(exchange, exchange.bodyLimitExceeded() ? 413 : 400,
                           exchange.bodyLimitExceeded() ? "request body too large"
                                                        : "invalid request body",
                           true);
            return;
        }
        body.append(buffer, static_cast<size_t>(count));
    }
    if (exceedsUtf16CodeUnitLimit(body, 4096)) {
        sendSetupError(exchange, 413, "request body too large", true);
        return;
    }

    const Json payload = Json::parse(body);
    const auto answerControl = [&exchange](const Json &answer) {
        (void)exchange.respond(200,
                               {{"Content-Type", "application/json; charset=utf-8"},
                                {"Cache-Control", "no-store"},
                                {"X-Content-Type-Options", "nosniff"}},
                               answer.dump());
    };
    const auto refuseControl = [&answerControl](const std::string &error) {
        Json refusal = Json::object();
        refusal.set("ok", Json::flag(false));
        refusal.set("error", Json::text(error));
        answerControl(refusal);
    };
    if (!payload.isObject() && !payload.isArray()) {
        sendSetupError(exchange, 400, "malformed JSON");
        return;
    }
    if (!config_.allowControl) {
        refuseControl(say::msg("srv.controlsOff", "controls disabled in config"));
        return;
    }
    const std::string action = payload.isObject() ? payload["action"].string() : "";
    const Json setting = payload["value"];
    {
        Json settingResponse;
        if (serverSettingControl(action, payload["value"], settingResponse)) {
            sendMetricsJson(exchange, settingResponse.dump());
            return;
        }
    }
    if (action == "screensaver") {
        // LG's own screen saver, as its idle timer starts it; the TV refuses it
        // over Live TV and HDMI inputs.
        LunaReply saverReply;
        const bool answered = waitForLuna(luna_, "com.webos.service.tvpower/power/turnOnScreenSaver",
                                          Json::object(), saverReply);
        Json result = Json::object();
        const bool started = answered && saverReply.response["returnValue"].boolean();
        result.set("ok", Json::flag(started));
        if (!started)
            result.set("error", Json::text(saverReply.response["errorText"].string().empty()
                ? std::string("the TV would not start its screen saver here")
                : saverReply.response["errorText"].string()));
        sendMetricsJson(exchange, result.dump());
        return;
    }
    const bool consentAction = action == "consent";
    const bool acrAction = action == "acr";
    const bool lgAdsAction = action == "lgAds";
    const bool limitAdTrackingAction = action == "limitAdTracking";
    const bool clearAdCookiesAction = action == "clearAdCookies";
    const bool resetAdIdAction = action == "resetAdId";
    const bool adBlockAction = action == "adblock" || action == "setAdBlock" ||
                               action == "toggleAdBlock";
    const bool blockTvUpdatesAction = action == "blockTvUpdates";
    const service::LgSettingWrite lgSetting = action == "lgSetting"
        ? service::lgSettingWrite(payload["value"])
        : service::LgSettingWrite();
    const bool lgSettingAction = action == "lgSetting" && lgSetting.handled;
    const bool volumeAction = action == "volume";
    const bool volumeStepAction = action == "volumeStep";
    const bool muteAction = action == "mute";
    const bool powerOffAction = action == "powerOff";
    const bool powerOnAction = action == "powerOn";
    const bool soundOutputAction = action == "sound_output" || action == "soundOutput";
    const bool screenOffAction = action == "screenOff";
    const bool screenOnAction = action == "screenOn";
    const bool inputAction = action == "input";
    const bool pictureModeAction = action == "picture_mode" || action == "pictureMode";
    const bool energySavingAction = action == "energySaving";
    const bool backlightAction = action == "backlight";
    const bool standbyLightAction = action == "standbyLight";
    const bool logoLightAction = action == "logoLight";
    const bool screenShiftAction = action == "screenShift";
    const bool logoDimmingAction = action == "logoDimming";
    const bool alwaysReadyAction = action == "alwaysReady";
    const bool alwaysReadyScreenAction = action == "alwaysReadyScreen";
    const bool alwaysReadyOffStartAction = action == "alwaysReadyOffStart";
    const bool wakeOnLanAction = action == "wakeOnLan";
    const bool lgLogoAction = action == "lgLogo";
    const bool sleepTimerAction = action == "sleepTimer";
    const bool quickBootAction = action == "quickBoot";
    const bool deviceDetectionAction = action == "deviceDetection";
    const bool powerTimerAction = action == "powerTimer";
    const bool launchUrlAction = action == "launch_url" || action == "launchUrl";
    const bool launchAppAction = action == "launch_app" || action == "launchApp";
    const bool closeAppAction = action == "close_app" || action == "closeApp";
    const bool piccapAction = action == "piccap";
    const bool playbackAction = action == "playback" || action == "media";
    const bool toastAction = action == "toast";
    const bool oledProtectionAction = action == "oledProtection";
    const bool refresherScheduleAction = action == "refresherSchedule";
    const bool refresherCancelAction = action == "refresherCancel";
    const bool refresherAction = refresherScheduleAction || refresherCancelAction;
    const bool serviceMenuOpenAction = action == "serviceMenuOpen";
    const bool serviceMenuLockAction = action == "serviceMenuLock";
    const Json oledProtectionKeyValue = payload["value"]["key"];
    const std::string oledProtectionKey =
        service::javascriptTruthy(oledProtectionKeyValue)
            ? service::javascriptString(oledProtectionKeyValue) : std::string();
    const bool oledProtectionEnabled = service::javascriptTruthy(
        payload["value"]["enabled"]);
    const bool homeKeyAction = action == "rcu" &&
        service::controlRemoteHome(payload["value"]);
    const bool mediaToggle = payload["value"].isString() &&
        (payload["value"].string() == "playPause" ||
         payload["value"].string() == "playpause");
    int playbackKeyCode = 0;
    const int remoteKeyCode = action == "rcu"
        ? service::controlRemoteKeyCode(payload["value"]) : 0;
    const bool remoteKeyAction = remoteKeyCode > 0;
    if (!volumeAction && !volumeStepAction && !muteAction && !powerOffAction &&
        !powerOnAction &&
        !soundOutputAction && !screenOffAction &&
        !screenOnAction && !inputAction && !pictureModeAction && !energySavingAction &&
        !backlightAction && !standbyLightAction && !logoLightAction &&
        !screenShiftAction && !logoDimmingAction &&
        !alwaysReadyAction && !alwaysReadyScreenAction &&
        !alwaysReadyOffStartAction && !wakeOnLanAction && !lgLogoAction &&
        !lgSettingAction &&
        !sleepTimerAction && !quickBootAction && !deviceDetectionAction &&
        !powerTimerAction &&
        !launchUrlAction && !launchAppAction && !closeAppAction &&
        !piccapAction && !remoteKeyAction && !homeKeyAction && !playbackAction &&
        !toastAction && !oledProtectionAction && !refresherAction &&
        !serviceMenuOpenAction &&
        !serviceMenuLockAction && !consentAction && !acrAction && !lgAdsAction &&
        !limitAdTrackingAction &&
        !clearAdCookiesAction && !resetAdIdAction && !adBlockAction &&
        !blockTvUpdatesAction) {
        invalidateLgSettingsCache();
        if (action == "lgSetting") {
            refuseControl(payload["value"].isObject() && payload["value"]["id"].isString()
                ? say::msg("srv.lgsettings.unknown", "Unknown setting")
                : std::string("lgSetting needs an id"));
        } else if (action == "rcu") {
            const Json key = payload["value"];
            std::string name = key.isString() ? key.string()
                : key.isNumber() ? compactNumber(key.number()) : std::string();
            name = trimmedText(name);
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            refuseControl("unknown key: " + name);
        } else {
            refuseControl("unknown action");
        }
        return;
    }
    if ((powerOffAction || powerOnAction) && !config_.allowPower) {
        // Never start a power transition against the file-only policy.
        refuseControl(say::msg("srv.powerOff", "power actions disabled (set allowPower)"));
        return;
    }
    if (consentAction) {
        setConsentControl(exchange, payload["value"]);
        return;
    }
    if (acrAction) {
        setAcrControl(exchange, payload["value"]);
        return;
    }
    if (lgAdsAction) {
        setLgAdsControl(exchange, payload["value"]);
        return;
    }
    if (limitAdTrackingAction) {
        setLimitAdTrackingControl(exchange, payload["value"]);
        return;
    }
    if (clearAdCookiesAction) {
        clearAdCookiesControl(exchange);
        return;
    }
    if (resetAdIdAction) {
        resetAdIdControl(exchange);
        return;
    }
    if (adBlockAction || blockTvUpdatesAction) {
        const auto sendResult = [&exchange](const Json &result) {
            (void)exchange.respond(200,
                                   {{"Content-Type", "application/json; charset=utf-8"},
                                    {"Cache-Control", "no-store"},
                                    {"X-Content-Type-Options", "nosniff"}},
                                   result.dump());
        };
        if (!adBlockManager_ || !commandPolicy_) {
            Json failure = Json::object();
            failure.set("ok", Json::flag(false));
            failure.set("error", Json::text("native ad-block service is unavailable"));
            sendResult(failure);
            return;
        }
        CommandPolicySpec localCommand;
        localCommand.action = adBlockAction ? "control.adblock" : "control.block-tv-updates";
        localCommand.uri = "native/hosts-table/apply";
        localCommand.timeout = std::chrono::milliseconds(3000);
        localCommand.resource = "hosts-table";
        const CommandPolicyContext context = controlPolicyContext(config_);
        Json operationResult;
        LunaReply localReply;
        const CommandDecision decision = commandPolicy_->executeLocal(
            localCommand, context, false,
            [this, &payload, action, blockTvUpdatesAction, &operationResult]() {
                if (blockTvUpdatesAction) {
                    const Json value = payload["value"];
                    const bool on = value.isBoolean() ? value.boolean()
                        : value.isString() &&
                            (value.string() == "on" || value.string() == "true");
                    if (updateBlocker_) {
                        operationResult = updateBlocker_->setBlocked(on);
                        operationResult.set("ok", Json::flag(true));
                        operationResult.set("tvUpdatesBlocked", Json::flag(on));
                        return true;
                    }
                    operationResult = adBlockManager_->setTvUpdatesBlocked(on);
                    return operationResult["ok"].isBoolean() &&
                           operationResult["ok"].boolean();
                }
                std::string requested = payload["value"].valid()
                    ? service::javascriptString(payload["value"]) : std::string();
                std::transform(requested.begin(), requested.end(), requested.begin(),
                               [](unsigned char character) {
                                   return static_cast<char>(std::tolower(character));
                               });
                if (action == "toggleAdBlock" || requested == "toggle") {
                    const service::AdBlockStore &store = adBlockManager_->store();
                    requested = store.mode() != "off" && store.tableMounted()
                        ? "off" : "full";
                } else if (requested != "off" && requested != "ads" &&
                           requested != "full") {
                    const Json value = payload["value"];
                    const bool enabled = (value.isBoolean() && value.boolean()) ||
                        requested == "on" || requested == "true" || requested == "1";
                    requested = enabled ? "full" : "off";
                }
                operationResult = adBlockManager_->setMode(requested);
                return operationResult["ok"].isBoolean() &&
                       operationResult["ok"].boolean();
            }, localReply);
        const bool succeeded = decision.kind == CommandDecisionKind::Allowed &&
            localReply.response["returnValue"].isBoolean() &&
            localReply.response["returnValue"].boolean();
        if (succeeded) {
            invalidateNodeControlCaches();
            sendResult(operationResult);
            return;
        }
        if (!operationResult.isObject() || operationResult["ok"].boolean()) {
            operationResult = Json::object();
            operationResult.set("ok", Json::flag(false));
            const std::string error = !localReply.error.empty() ? localReply.error
                : !localReply.response["errorText"].string().empty()
                    ? localReply.response["errorText"].string()
                    : !decision.reason.empty() ? decision.reason
                    : "could not update the hosts table";
            operationResult.set("error", Json::text(error));
        }
        sendResult(operationResult);
        return;
    }

    const std::string inputAppId =
        inputAction ? service::controlInputAppId(payload["value"]) : std::string();
    if (inputAction && inputAppId.empty()) {
        Json response = Json::object();
        response.set("ok", Json::flag(false));
        response.set("error", Json::text("unknown input"));
        (void)exchange.respond(200,
                               {{"Content-Type", "application/json; charset=utf-8"},
                                {"Cache-Control", "no-store"},
                                {"X-Content-Type-Options", "nosniff"}},
                               response.dump());
        return;
    }

    const std::string pictureMode =
        pictureModeAction ? service::controlPictureModeTarget(payload["value"]) : std::string();
    std::string energySaving;
    const bool validEnergySaving = !energySavingAction ||
        service::controlEnergySavingTarget(payload["value"], energySaving);
    int backlight = 0;
    const bool validBacklight = !backlightAction ||
        service::controlBacklightTarget(payload["value"], backlight);
    std::string logoDimming;
    const bool validLogoDimming = !logoDimmingAction ||
        service::controlLogoDimmingTarget(payload["value"], logoDimming);
    int alwaysReadyOffStartHour = 0;
    const bool validAlwaysReadyOffStart = !alwaysReadyOffStartAction ||
        service::controlAlwaysReadyOffStartHour(payload["value"],
                                                alwaysReadyOffStartHour);
    std::string sleepTimer;
    const bool validSleepTimer = !sleepTimerAction ||
        service::controlSleepTimerTarget(payload["value"], sleepTimer);
    std::string launchUrl;
    const bool validLaunchUrl = !launchUrlAction ||
        service::controlLaunchUrlTarget(payload["value"], launchUrl);
    const std::string closeAppId =
        closeAppAction ? service::controlCloseAppId(payload["value"]) : std::string();
    const std::string soundOutput = soundOutputAction
        ? service::controlSoundOutputTarget(payload["value"]) : std::string();
    const std::string requestedAppId =
        launchAppAction ? service::controlCloseAppId(payload["value"]) : std::string();
    const auto sendControlFailure = [&exchange](const std::string &error) {
        Json response = Json::object();
        response.set("ok", Json::flag(false));
        response.set("error", Json::text(error));
        (void)exchange.respond(200,
                               {{"Content-Type", "application/json; charset=utf-8"},
                                {"Cache-Control", "no-store"},
                                {"X-Content-Type-Options", "nosniff"}},
                               response.dump());
    };
    if (action == "piccap") {
        setPiccapControl(exchange, payload["value"]);
        return;
    }
    if (lgSettingAction && !lgSetting.valid) {
        sendControlFailure(lgSetting.error);
        return;
    }
    service::PowerTimerChange powerTimer;
    std::string powerTimerError;
    const bool validPowerTimer = !powerTimerAction ||
        service::controlPowerTimerChange(payload["value"], powerTimer,
                                         powerTimerError);
    const CommandPolicyContext policyContext = controlPolicyContext(config_);
    const auto command = [this, &policyContext](const std::string &commandAction,
                                                const std::string &commandUri,
                                                const Json &commandPayload,
                                                const std::string &resource,
                                                bool requiresPower,
                                                LunaReply &commandReply) {
        return waitForCommandPolicyLuna(
            luna_, commandPolicy_, policyContext, commandAction, commandUri,
            commandPayload, resource, requiresPower, commandReply);
    };
    if (pictureModeAction && pictureMode.empty()) {
        sendControlFailure("missing picture mode");
        return;
    }
    if (energySavingAction && !validEnergySaving) {
        sendControlFailure("energy saving must be one of auto, off, min, med, max, screen_off");
        return;
    }
    if (backlightAction && !validBacklight) {
        sendControlFailure("backlight must be between 0 and 100");
        return;
    }
    if (logoDimmingAction && !validLogoDimming) {
        sendControlFailure("logo dimming takes off, light, strong");
        return;
    }
    if (alwaysReadyOffStartAction && !validAlwaysReadyOffStart) {
        sendControlFailure(say::msg("srv.arOff.badHour", "the start must be an hour from 0 to 23"));
        return;
    }
    if (sleepTimerAction && !validSleepTimer) {
        sendControlFailure("sleep timer must be one of off, 10, 30, 60, 90, 120");
        return;
    }
    if (powerTimerAction && !validPowerTimer) {
        sendControlFailure(powerTimerError);
        return;
    }
    if (launchUrlAction && !validLaunchUrl) {
        sendControlFailure("url must start with http:// or https://");
        return;
    }
    if (closeAppAction && closeAppId.empty()) {
        sendControlFailure("missing app id");
        return;
    }
    if (launchAppAction && requestedAppId.empty()) {
        sendControlFailure("missing app id");
        return;
    }
    if (soundOutputAction && soundOutput.empty()) {
        sendControlFailure("missing sound output");
        return;
    }
    if (oledProtectionAction && oledProtectionKey != "gsr" &&
        oledProtectionKey != "tpc") {
        sendControlFailure("unknown protection: " + oledProtectionKey);
        return;
    }

    Json requestPayload = Json::object();
    const int step = volumeStepAction ? service::controlVolumeStep(payload["value"]) : 0;
    const int target = volumeAction ? service::controlVolumeTarget(payload["value"]) : 0;
    const bool mute = muteAction && service::controlMuteTarget(payload["value"]);
    std::string uri = volumeAction ? "com.webos.audio/setVolume"
        : muteAction ? "com.webos.audio/setMuted"
        : powerOffAction ? "com.webos.service.tvpower/power/powerOff"
        : powerOnAction ? "com.webos.service.tvpower/power/powerOn"
        : soundOutputAction ? "com.webos.service.settings/setSystemSettings"
        : sleepTimerAction ? "com.webos.service.tvReservationAgent/timer/sleep/add"
        : quickBootAction || deviceDetectionAction || powerTimerAction
            ? "com.webos.service.settings/setSystemSettings"
        : lgSettingAction ? "com.webos.service.settings/setSystemSettings"
        : inputAction ? "com.webos.applicationManager/launch"
        : launchUrlAction ? "com.webos.applicationManager/launch"
        : launchAppAction ? "com.webos.applicationManager/launch"
        : closeAppAction ? "com.webos.applicationManager/closeByAppId"
        : homeKeyAction ? "com.webos.applicationManager/launch"
        : playbackAction ? "native/input/writeKey"
        : toastAction ? "com.webos.notification/createToast"
        : serviceMenuOpenAction ? "com.webos.applicationManager/launch"
        : serviceMenuLockAction ? "com.webos.settingsservice/setSystemSettings"
        : oledProtectionAction ? "com.webos.service.oledepl/getGlobalStressReduction"
        : refresherAction ? "com.webos.service.tv.display/requestClearPanelNoise"
        : remoteKeyAction ? "com.webos.service.networkinput/test/sendKeyCode"
        : pictureModeAction || energySavingAction || backlightAction ||
                standbyLightAction || logoLightAction || screenShiftAction ||
                logoDimmingAction || alwaysReadyAction || alwaysReadyScreenAction ||
                alwaysReadyOffStartAction || wakeOnLanAction || lgLogoAction
            ? "com.webos.service.settings/setSystemSettings"
        : screenOffAction ? "com.webos.service.tvpower/power/turnOffScreen"
                          : "com.webos.service.tvpower/power/turnOnScreen";
    if (volumeAction)
        requestPayload.set("volume", Json::numeric(target));
    else if (muteAction)
        requestPayload.set("muted", Json::flag(mute));
    else if (powerOffAction || powerOnAction)
        requestPayload.set("reason", Json::text("remoteKey"));
    else if (inputAction)
        requestPayload.set("id", Json::text(inputAppId));
    else if (launchUrlAction) {
        requestPayload.set("id", Json::text("com.webos.app.browser"));
        Json params = Json::object();
        params.set("target", Json::text(launchUrl));
        requestPayload.set("params", params);
    } else if (launchAppAction) {
        requestPayload.set("id", Json::text(requestedAppId));
    } else if (closeAppAction) {
        requestPayload.set("id", Json::text(closeAppId));
    } else if (homeKeyAction) {
        requestPayload.set("id", Json::text("com.webos.app.home"));
    } else if (toastAction) {
        requestPayload.set("sourceId", Json::text("com.webos.app.home"));
        requestPayload.set("message", Json::text(
            service::controlToastMessage(payload["value"])));
    } else if (refresherAction) {
        requestPayload.set("mode", Json::text(
            refresherScheduleAction ? "schedule" : "cancel_schedule"));
    } else if (serviceMenuOpenAction) {
        requestPayload.set("id", Json::text("com.webos.app.factorywin"));
        Json params = Json::object();
        params.set("irKey", Json::text(
            service::controlServiceMenuTarget(payload["value"])));
        requestPayload.set("params", params);
    } else if (serviceMenuLockAction) {
        requestPayload.set("category", Json::text("other"));
        Json settings = Json::object();
        settings.set("svcMenuFlag", Json::flag(service::javascriptTruthy(
            payload["value"]["locked"])));
        requestPayload.set("settings", settings);
    } else if (remoteKeyAction) {
        requestPayload.set("keyCode", Json::numeric(remoteKeyCode));
    } else if (soundOutputAction) {
        requestPayload.set("category", Json::text("sound"));
        Json settings = Json::object();
        settings.set("soundOutput", Json::text(soundOutput));
        requestPayload.set("settings", settings);
    } else if (standbyLightAction || logoLightAction) {
        requestPayload.set("category", Json::text("option"));
        Json settings = Json::object();
        const std::string key = standbyLightAction ? "standByLight" : "logoLight";
        settings.set(key, Json::text(service::controlIndicatorLightTarget(payload["value"])
                                         ? "on" : "off"));
        requestPayload.set("settings", settings);
    } else if (screenShiftAction || logoDimmingAction) {
        requestPayload.set("category", Json::text("picture"));
        Json settings = Json::object();
        if (screenShiftAction)
            settings.set("screenShift", Json::text(
                service::controlIndicatorLightTarget(payload["value"]) ? "on" : "off"));
        else
            settings.set("logoLuminanceAdjust", Json::text(logoDimming));
        requestPayload.set("settings", settings);
    } else if (alwaysReadyAction || alwaysReadyScreenAction ||
               alwaysReadyOffStartAction) {
        requestPayload.set("category", Json::text("general"));
        Json settings = Json::object();
        if (alwaysReadyAction) {
            settings.set("alwaysOn", Json::text(
                service::controlIndicatorLightTarget(payload["value"]) ? "on" : "off"));
        } else if (alwaysReadyScreenAction) {
            settings.set("lifeOnScreenMode", Json::text(
                service::controlIndicatorLightTarget(payload["value"])
                    ? "allEnabled" : "off"));
        } else {
            settings.set("alwaysOnDisableStartHour",
                         Json::text(std::to_string(alwaysReadyOffStartHour)));
            settings.set("alwaysOnDisableStartMinute", Json::text("0"));
            settings.set("alwaysOnDisableEndHour", Json::text(
                std::to_string((alwaysReadyOffStartHour + 5) % 24)));
            settings.set("alwaysOnDisableEndMinute", Json::text("0"));
        }
        requestPayload.set("settings", settings);
    } else if (wakeOnLanAction) {
        requestPayload.set("category", Json::text("network"));
        Json settings = Json::object();
        settings.set("wolwowlOnOff", Json::text(
            service::controlIndicatorLightTarget(payload["value"]) ? "true" : "false"));
        requestPayload.set("settings", settings);
    } else if (lgLogoAction) {
        requestPayload.set("category", Json::text("other"));
        Json settings = Json::object();
        settings.set("lgLogoDisplay", Json::text(
            service::controlIndicatorLightTarget(payload["value"]) ? "on" : "off"));
        requestPayload.set("settings", settings);
    } else if (lgSettingAction) {
        requestPayload.set("category", Json::text(lgSetting.category));
        Json settings = Json::object();
        settings.set(lgSetting.key, lgSetting.storedValue);
        requestPayload.set("settings", settings);
    } else if (sleepTimerAction) {
        // LG's own Timers menu and quick settings start it this way, 0 cancelling.
        requestPayload.set("sleepTimeMinute", Json::numeric(
            sleepTimer == "off" ? 0 : std::atoi(sleepTimer.c_str())));
    } else if (quickBootAction || deviceDetectionAction) {
        requestPayload.set("category", Json::text(quickBootAction ? "option" : "other"));
        Json settings = Json::object();
        const std::string key = quickBootAction ? "quickStartMode" : "ueiEnable";
        settings.set(key, Json::text(service::controlIndicatorLightTarget(payload["value"])
                                         ? "on" : "off"));
        requestPayload.set("settings", settings);
    } else if (powerTimerAction) {
        requestPayload.set("category", Json::text("time"));
        requestPayload.set("settings", powerTimer.settings);
    } else if (pictureModeAction || energySavingAction || backlightAction) {
        requestPayload.set("category", Json::text("picture"));
        Json settings = Json::object();
        if (pictureModeAction)
            settings.set("pictureMode", Json::text(pictureMode));
        else if (backlightAction)
            settings.set("backlight", Json::text(std::to_string(backlight)));
        else {
            settings.set("energySaving", Json::text(energySaving));
            settings.set("energySavingModified", Json::text("true"));
        }
        requestPayload.set("settings", settings);
    }
    LunaReply reply;
    bool answered = false;
    bool succeeded = false;
    std::string actionError;
    bool serviceMenuLockWriteSucceeded = false;
    bool serviceMenuLockStateAvailable = false;
    Json serviceMenuLockFlag;
    const bool serviceMenuLockTarget = service::javascriptTruthy(
        payload["value"]["locked"]);
    bool oledProtectionWriteAttempted = false;
    bool refresherWriteAttempted = false;
    Json oledProtectionState;
    if (volumeStepAction) {
        // A step reads the current level before writing its target, so it must
        // serialize with direct volume changes for the whole read-modify-write.
        std::lock_guard<std::mutex> commandLock(volumeControlMutex_);
        if (step == 1 || step == -1) {
            Json keyRequest = Json::object();
            keyRequest.set("keyCode", Json::numeric(step == 1 ? 115 : 114));
            LunaReply keyReply;
            const bool keyAnswered = command(
                "control.volume-step", "com.webos.service.networkinput/test/sendKeyCode",
                keyRequest, "audio-volume", false, keyReply);
            if (keyAnswered && keyReply.response["returnValue"].boolean()) {
                reply = keyReply;
                answered = true;
                succeeded = true;
            } else {
                const std::string fallbackUri = step == 1
                    ? "com.webos.audio/volumeUp" : "com.webos.audio/volumeDown";
                answered = command("control.volume-step", fallbackUri, Json::object(),
                                   "audio-volume", false, reply);
                succeeded = answered && reply.response["returnValue"].boolean();
            }
        } else {
            double currentVolume = 10;
            LunaReply masterReply;
            const bool masterAnswered = waitForLuna(
                luna_, "com.webos.service.audio/master/getVolume", Json::object(),
                masterReply);
            const Json masterVolume = masterReply.response["volumeStatus"]["volume"];
            if (masterAnswered && masterVolume.isNumber()) {
                currentVolume = masterVolume.number();
            } else {
                LunaReply legacyReply;
                if (waitForLuna(luna_, "com.webos.audio/getVolume", Json::object(),
                                legacyReply) && legacyReply.response["volume"].isNumber())
                    currentVolume = legacyReply.response["volume"].number();
            }
            const double targetVolume =
                std::max(0.0, std::min(100.0, currentVolume + step));
            Json setRequest = Json::object();
            setRequest.set("volume", Json::numeric(targetVolume));
            answered = command("control.volume-step", "com.webos.audio/setVolume",
                               setRequest, "audio-volume", false, reply);
            succeeded = answered && reply.response["returnValue"].boolean();
        }
    } else {
        std::mutex &commandMutex = volumeAction ? volumeControlMutex_
            : muteAction ? muteControlMutex_
            : toastAction ? notificationControlMutex_
            : oledProtectionAction || refresherAction ? oledControlMutex_
            : serviceMenuOpenAction ? applicationControlMutex_
            : serviceMenuLockAction ? systemSettingsControlMutex_
            : remoteKeyAction || homeKeyAction || playbackAction ? remoteInputControlMutex_
            : powerOffAction || powerOnAction ? powerControlMutex_
            : inputAction ? inputControlMutex_
            : soundOutputAction ? systemSettingsControlMutex_
            : sleepTimerAction || quickBootAction || deviceDetectionAction ||
                    powerTimerAction || alwaysReadyAction || alwaysReadyScreenAction ||
                    alwaysReadyOffStartAction || wakeOnLanAction || lgLogoAction ||
                    lgSettingAction || serviceMenuLockAction
                ? systemSettingsControlMutex_
            : launchUrlAction || launchAppAction || closeAppAction ? applicationControlMutex_
            : pictureModeAction || energySavingAction || backlightAction ||
                    standbyLightAction || logoLightAction || screenShiftAction ||
                    logoDimmingAction
                ? systemSettingsControlMutex_
            : screenOffAction ? screenOffControlMutex_ : screenOnControlMutex_;
        std::lock_guard<std::mutex> commandLock(commandMutex);
        if (oledProtectionAction) {
            const auto readSyspropState = [this]() {
                Json request = Json::object();
                Json keys = Json::array();
                keys.add(Json::text("OledTPC"));
                keys.add(Json::text("OledGSR"));
                request.set("keys", keys);
                LunaReply stateReply;
                if (!waitForLuna(
                        luna_, "com.webos.service.tv.systemproperty/getProperties",
                        request, stateReply) ||
                    !stateReply.response["returnValue"].boolean() ||
                    !stateReply.response["OledTPC"].valid())
                    return Json();
                Json state = Json::object();
                state.set("gsr", Json::flag(
                    service::javascriptString(stateReply.response["OledGSR"]) ==
                    "true"));
                state.set("tpc", Json::flag(
                    service::javascriptString(stateReply.response["OledTPC"]) ==
                    "true"));
                state.set("gsrStressCount", Json());
                return state;
            };
            const auto readEplState = [this, &readSyspropState](bool &usingEpl) {
                LunaReply gsrReply;
                if (!waitForLuna(
                        luna_, "com.webos.service.oledepl/getGlobalStressReduction",
                        Json::object(), gsrReply) ||
                    !gsrReply.response["returnValue"].boolean()) {
                    usingEpl = false;
                    return readSyspropState();
                }
                usingEpl = true;
                Json state = Json::object();
                state.set("gsr", Json::flag(gsrReply.response["enable"].boolean()));
                state.set("gsrStressCount",
                    gsrReply.response["stressCount"].isNumber()
                        ? gsrReply.response["stressCount"] : Json());
                LunaReply tpcReply;
                if (waitForLuna(
                        luna_, "com.webos.service.oledepl/getTemporalPeakControl",
                        Json::object(), tpcReply) &&
                    tpcReply.response["returnValue"].boolean())
                    state.set("tpc", Json::flag(tpcReply.response["enable"].boolean()));
                else
                    state.set("tpc", Json());
                return state;
            };
            bool usingEpl = false;
            const Json initialState = readEplState(usingEpl);
            if (!usingEpl && !initialState.isObject()) {
                actionError = say::msg("srv.oled.notOffered", "this TV does not offer the control");
            } else {
                if (usingEpl) {
                    uri = oledProtectionKey == "gsr"
                        ? "com.webos.service.oledepl/setGlobalStressReduction"
                        : "com.webos.service.oledepl/setTemporalPeakControl";
                    requestPayload.set("enable", Json::flag(oledProtectionEnabled));
                } else {
                    uri = "com.webos.service.tv.systemproperty/setProperties";
                    requestPayload.set(
                        oledProtectionKey == "gsr" ? "OledGSR" : "OledTPC",
                        Json::text(oledProtectionEnabled ? "true" : "false"));
                }
                oledProtectionWriteAttempted = true;
                answered = waitForCommandPolicyLuna(
                    luna_, commandPolicy_, policyContext,
                    "control.oled-protection", uri, requestPayload,
                    "oled-panel", false, reply);
                succeeded = answered && reply.response["returnValue"].boolean();
                if (!succeeded) {
                    actionError = "the TV would not change it";
                } else {
                    bool readbackUsesEpl = usingEpl;
                    oledProtectionState = usingEpl
                        ? readEplState(readbackUsesEpl) : readSyspropState();
                    const Json current = oledProtectionState[oledProtectionKey];
                    succeeded = current.isBoolean() &&
                        current.boolean() == oledProtectionEnabled;
                    if (!succeeded)
                        actionError = say::msg("srv.notTaken", "the setting did not take");
                }
            }
        } else if (refresherAction) {
            refresherWriteAttempted = true;
            answered = waitForCommandPolicyLuna(
                luna_, commandPolicy_, policyContext,
                refresherScheduleAction ? "control.refresher-schedule"
                                        : "control.refresher-cancel",
                uri, requestPayload, "oled-panel", false, reply);
            succeeded = answered && reply.response["returnValue"].boolean();
        } else if (serviceMenuLockAction) {
            answered = waitForCommandPolicyLuna(
                luna_, commandPolicy_, policyContext,
                "control.service-menu-lock", uri, requestPayload,
                "system-settings", false, reply);
            succeeded = answered && reply.response["returnValue"].boolean();
            serviceMenuLockWriteSucceeded = succeeded;
            if (serviceMenuLockWriteSucceeded) {
                Json stateRequest = Json::object();
                stateRequest.set("category", Json::text("other"));
                Json keys = Json::array();
                keys.add(Json::text("svcMenuFlag"));
                stateRequest.set("keys", keys);
                LunaReply stateReply;
                (void)waitForLuna(
                    luna_, "com.webos.settingsservice/getSystemSettings",
                    stateRequest, stateReply);
                serviceMenuLockFlag =
                    stateReply.response["settings"]["svcMenuFlag"];
                serviceMenuLockStateAvailable =
                    stateReply.response["returnValue"].boolean() &&
                    serviceMenuLockFlag.valid();
                succeeded = serviceMenuLockStateAvailable &&
                    (serviceMenuLockFlag.isBoolean() &&
                     serviceMenuLockFlag.boolean()) == serviceMenuLockTarget;
                if (!succeeded)
                    actionError = say::msg("srv.notTaken", "the setting did not take");
            } else {
                actionError = "the TV would not change it";
            }
        } else if (toastAction) {
            answered = waitForCommandPolicyLuna(
                luna_, commandPolicy_, policyContext, "control.toast", uri,
                requestPayload, "notifications", false, reply,
                "com.webos.app.home");
            succeeded = answered && reply.response["returnValue"].boolean();
        } else if (homeKeyAction) {
            answered = waitForCommandPolicyLuna(
                luna_, commandPolicy_, policyContext, "control.remote-home-app", uri,
                requestPayload, "remote-input", false, reply,
                "com.webos.app.home", true);
            succeeded = answered && reply.response["returnValue"].boolean();
            if (!succeeded && commandPolicy_) {
                CommandPolicySpec localCommand;
                localCommand.action = "control.remote-home-key";
                localCommand.uri = "native/input/writeKey";
                localCommand.timeout = std::chrono::milliseconds(2500);
                localCommand.resource = "remote-input";
                const CommandDecision decision = commandPolicy_->executeLocal(
                    localCommand, policyContext, false,
                    [this]() {
                        return service::injectRemoteHomeKey(procRoot_, systemRoot_);
                    }, reply);
                answered = decision.kind == CommandDecisionKind::Allowed &&
                           reply.response["returnValue"].boolean();
                succeeded = answered;
            }
        } else if (remoteKeyAction) {
            answered = waitForCommandPolicyLuna(
                luna_, commandPolicy_, policyContext, "control.remote-key", uri,
                requestPayload, "remote-input", false, reply, std::string(), true);
            succeeded = answered && reply.response["returnValue"].boolean();
        } else if (playbackAction) {
            std::string playState;
            std::string playerType;
            if (mediaToggle) {
                if (stateSubscriptions_ && stateSubscriptions_->isLive("media")) {
                    const Json encoded =
                        stateSubscriptions_->snapshot()["media"]["snapshot"];
                    if (encoded.isString()) {
                        const Json media = Json::parse(encoded.string());
                        playState = media["state"].string();
                        playerType = media["playerType"].string();
                    }
                } else {
                    readMediaStateForControl(luna_, mediaAcbAbsent_, playState,
                                             playerType);
                }
            }
            playbackKeyCode = service::controlMediaKeyCode(
                payload["value"], playState, playerType);
            if (playbackKeyCode > 0 && commandPolicy_) {
                CommandPolicySpec localCommand;
                localCommand.action = "control.media-key";
                localCommand.uri = uri;
                localCommand.timeout = std::chrono::milliseconds(3500);
                localCommand.resource = "remote-input";
                const CommandDecision decision = commandPolicy_->executeLocal(
                    localCommand, policyContext, false,
                    [this, playbackKeyCode]() {
                        return service::injectRemoteMediaKey(
                            procRoot_, systemRoot_,
                            static_cast<unsigned>(playbackKeyCode));
                    }, reply);
                answered = decision.kind == CommandDecisionKind::Allowed &&
                           reply.response["returnValue"].boolean();
                succeeded = answered;
            }
        } else if (powerOffAction) {
            Json remoteRequest = Json::object();
            remoteRequest.set("reason", Json::text("remoteKey"));
            LunaReply remoteReply;
            answered = command("control.power-off",
                               "com.webos.service.tvpower/power/powerOff",
                               remoteRequest, "tv-power", true, remoteReply);
            reply = remoteReply;
            succeeded = answered && remoteReply.response["returnValue"].boolean();
            if (!succeeded) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1500));
                LunaReply stateReply;
                const bool stateAnswered = waitForLuna(
                    luna_, "com.webos.service.tvpower/power/getPowerState",
                    Json::object(), stateReply);
                const Json power = names::powerState(
                    Json::text(stateReply.response["state"].string()));
                if (stateAnswered && power["display"].string() != "Unknown" &&
                    !power["systemOn"].boolean()) {
                    succeeded = true;
                } else {
                    Json retryRequest = Json::object();
                    retryRequest.set("reason", Json::text("localKey"));
                    LunaReply retryReply;
                    answered = command("control.power-off",
                                       "com.webos.service.tvpower/power/powerOff",
                                       retryRequest, "tv-power", true, retryReply);
                    reply = retryReply;
                    std::string errorText = retryReply.response["errorText"].string();
                    std::string lowerError = errorText;
                    std::transform(lowerError.begin(), lowerError.end(), lowerError.begin(),
                                   [](unsigned char character) {
                                       return static_cast<char>(std::tolower(character));
                                   });
                    succeeded = (answered &&
                                 retryReply.response["returnValue"].boolean()) ||
                                lowerError.find("power is busy") != std::string::npos;
                    if (!succeeded) {
                        if (errorText.empty())
                            errorText = remoteReply.response["errorText"].string();
                        if (errorText.empty())
                            errorText = retryReply.error;
                        actionError = errorText;
                    }
                }
            }
        } else if (powerOnAction) {
            Json remoteRequest = Json::object();
            remoteRequest.set("reason", Json::text("remoteKey"));
            LunaReply remoteReply;
            answered = command("control.power-on",
                               "com.webos.service.tvpower/power/powerOn",
                               remoteRequest, "tv-power", true, remoteReply);
            reply = remoteReply;
            succeeded = answered && remoteReply.response["returnValue"].boolean();
            if (!succeeded) {
                (void)command("control.power-on.cancel",
                              "com.webos.service.tv.power/cancelPowerOff",
                              Json::object(), "tv-power", true, reply);
                std::this_thread::sleep_for(std::chrono::milliseconds(1500));
                LunaReply stateReply;
                const bool stateAnswered = waitForLuna(
                    luna_, "com.webos.service.tvpower/power/getPowerState",
                    Json::object(), stateReply);
                if (stateAnswered &&
                    stateReply.response["state"].string() == "Active") {
                    succeeded = true;
                } else {
                    answered = command("control.power-on.screen-fallback",
                                       "com.webos.service.tvpower/power/turnOnScreen",
                                       Json::object(), "tv-power", true, reply);
                    succeeded = answered && reply.response["returnValue"].boolean();
                    if (!succeeded)
                        actionError = "the TV stayed in standby";
                }
            }
        } else if (powerTimerAction) {
            const std::string readUri =
                "com.webos.service.settings/getSystemSettings";
            Json readRequest = Json::object();
            readRequest.set("category", Json::text("time"));
            Json keys = Json::array();
            keys.add(Json::text(powerTimer.enableKey));
            keys.add(Json::text("onTimerAppId"));
            keys.add(Json::text("onTimerChannel"));
            readRequest.set("keys", keys);
            LunaReply current;
            (void)waitForLuna(luna_, readUri, readRequest, current);
            const Json currentSettings = current.response["settings"];
            const bool currentlyEnabled =
                currentSettings[powerTimer.enableKey].string() == "on";

            Json timerSettings = Json::object();
            for (const std::string &key : powerTimer.settings.keys())
                timerSettings.set(key, powerTimer.settings[key]);

            const auto writeTimerSettings = [&command, &answered, &reply](
                                               const Json &settings) {
                Json request = Json::object();
                request.set("category", Json::text("time"));
                request.set("settings", settings);
                answered = command("control.power-timer",
                                   "com.webos.service.settings/setSystemSettings",
                                   request, "system-settings", false, reply);
                return answered && reply.response["returnValue"].boolean();
            };

            if (powerTimer.disable) {
                timerSettings.set(powerTimer.enableKey, Json::text("off"));
                succeeded = writeTimerSettings(timerSettings);
            } else if (!powerTimer.enable && !currentlyEnabled) {
                succeeded = writeTimerSettings(timerSettings);
            } else {
                const Json currentApp = currentSettings["onTimerAppId"];
                const Json currentChannel = currentSettings["onTimerChannel"];
                const bool channelTruthy = currentChannel.isBoolean()
                    ? currentChannel.boolean()
                    : currentChannel.isNumber()
                        ? currentChannel.number() != 0
                    : currentChannel.isString()
                        ? !currentChannel.string().empty()
                        : currentChannel.valid();
                const bool channelAlreadySelected = channelTruthy &&
                    !(currentChannel.isString() &&
                      currentChannel.string() == "noChannel");
                if (powerTimer.timer == "on" && currentApp.isString() &&
                    currentApp.string() == "com.webos.app.livetv" &&
                    !channelAlreadySelected) {
                    Json appRequest = Json::object();
                    appRequest.set("id", Json::text("com.webos.app.home"));
                    LunaReply homeApp;
                    if (waitForLuna(luna_,
                                    "com.webos.applicationManager/getAppInfo",
                                    appRequest, homeApp) &&
                        homeApp.response["returnValue"].boolean()) {
                        timerSettings.set("onTimerAppId",
                                          Json::text("com.webos.app.home"));
                    }
                }

                Json disabled = Json::object();
                disabled.set(powerTimer.enableKey, Json::text("off"));
                Json enabled = Json::object();
                enabled.set(powerTimer.enableKey, Json::text("on"));
                if (writeTimerSettings(disabled)) {
                    if (timerSettings.keys().empty() ||
                        writeTimerSettings(timerSettings))
                        succeeded = writeTimerSettings(enabled);
                }
            }
        } else if (soundOutputAction) {
            const auto field = [](const Json &value) {
                if (value.isString()) return value.string();
                if (value.isNumber()) return value.dump();
                if (value.isBoolean()) return value.boolean() ? std::string("true")
                                                              : std::string("false");
                return std::string();
            };
            const auto route = [this, &field](std::string &value) {
                LunaReply current;
                if (waitForLuna(luna_, "com.webos.service.audio/master/getVolume",
                                Json::object(), current) &&
                    current.response["volumeStatus"].isObject()) {
                    const Json status = current.response["volumeStatus"];
                    value = field(status["soundOutput"]) + "," +
                            field(status["adjustVolume"]) + "," +
                            field(status["externalDeviceControl"]);
                    return true;
                }
                LunaReply legacy;
                if (waitForLuna(luna_, "com.webos.audio/getVolume", Json::object(), legacy)) {
                    value = field(legacy.response["scenario"]) + "," +
                            field(legacy.response["volume"]);
                    return true;
                }
                value.clear();
                return false;
            };
            std::string before;
            (void)route(before);
            const auto deadline = std::chrono::steady_clock::now() +
                                  std::chrono::seconds(4);
            const auto writeOutput = [&command](const std::string &target,
                                                LunaReply &result) {
                Json write = Json::object();
                write.set("category", Json::text("sound"));
                Json settings = Json::object();
                settings.set("soundOutput", Json::text(target));
                write.set("settings", settings);
                return command("control.sound-output",
                               "com.webos.service.settings/setSystemSettings", write,
                               "system-settings", false, result) &&
                       result.response["returnValue"].boolean();
            };
            succeeded = writeOutput(soundOutput, reply);
            const std::string alias = service::controlSoundOutputAlias(soundOutput);
            if (!succeeded && !alias.empty())
                succeeded = writeOutput(alias, reply);
            if (succeeded) {
                bool routed = false;
                do {
                    std::string current;
                    if (route(current) && current != before) {
                        routed = true;
                        break;
                    }
                    if (std::chrono::steady_clock::now() >= deadline)
                        break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(400));
                } while (true);
                // The legacy route reports success once the setting is accepted,
                // even when this firmware never reports the new output route.
                (void)routed;
                answered = true;
            }
        } else if (launchAppAction) {
            LunaReply appList;
            if (!waitForLuna(luna_, "com.webos.applicationManager/listApps",
                             Json::object(), appList) ||
                !appList.response["returnValue"].boolean() ||
                !appList.response["apps"].isArray()) {
                (void)proxy_.forwardBufferedBody(exchange, body);
                return;
            }
            bool isInstalledId = false;
            const Json apps = appList.response["apps"];
            const std::vector<Json> installed = apps.items();
            for (const Json &app : installed)
                if (app["id"].string() == requestedAppId) {
                    isInstalledId = true;
                    break;
                }
            std::string resolvedId = requestedAppId;
            if (!isInstalledId) {
                std::string wanted = requestedAppId;
                std::transform(wanted.begin(), wanted.end(), wanted.begin(),
                               [](unsigned char character) {
                                   return static_cast<char>(std::tolower(character));
                               });
                for (const Json &app : installed) {
                    std::string title = app["title"].string();
                    std::transform(title.begin(), title.end(), title.begin(),
                                   [](unsigned char character) {
                                       return static_cast<char>(std::tolower(character));
                                   });
                    if (title == wanted) {
                        resolvedId = app["id"].string();
                        break;
                    }
                }
            }
            requestPayload.set("id", Json::text(resolvedId));
        }
        if (!soundOutputAction && !powerOffAction && !powerOnAction &&
            !powerTimerAction && !remoteKeyAction && !homeKeyAction &&
            !playbackAction && !toastAction && !oledProtectionAction &&
            !refresherAction &&
            !serviceMenuLockAction) {
            if (pictureModeAction) {
                Json readRequest = Json::object();
                readRequest.set("category", Json::text("picture"));
                Json keys = Json::array();
                keys.add(Json::text("pictureMode"));
                readRequest.set("keys", keys);
                LunaReply current;
                (void)waitForLuna(luna_, "com.webos.service.settings/getSystemSettings",
                                  readRequest, current);
                const Json dimension = current.response["dimension"];
                if (dimension["input"].string() == "gallery") {
                    if (logger_)
                        logger_->info("control: picture mode refused while in Gallery");
                    sendControlFailure("picture mode is locked while in Gallery");
                    return;
                }
                if (dimension.isObject())
                    requestPayload.set("dimension", dimension);
            }
            if (lgSettingAction) {
                Json descriptionRequest = Json::object();
                descriptionRequest.set("category", Json::text(lgSetting.category));
                Json keys = Json::array();
                keys.add(Json::text(lgSetting.key));
                descriptionRequest.set("keys", keys);
                LunaReply description;
                // Game Optimizer rows are not input-greyable, but Node still
                // refreshes LG's description before every supported write.
                const bool described = waitForLuna(
                    luna_, "com.webos.service.settings/getSystemSettingDesc",
                    descriptionRequest, description);
                // LG's menu greys an HDMI input's settings out while another input
                // is on screen, but its service stores a write regardless, so the
                // greying is checked here, fresh, and honoured.
                if (described && lgSetting.greyable &&
                    description.response["results"][0]["ui"]["active"].isBoolean() &&
                    !description.response["results"][0]["ui"]["active"].boolean()) {
                    sendControlFailure(say::msg("lgs.inactive",
                        "Not available with the TV’s current input or sound output."));
                    return;
                }
            }
            const std::string policyAction = volumeAction ? "control.volume"
                : muteAction ? "control.mute"
                : inputAction ? "control.input"
                : launchUrlAction ? "control.launch-url"
                : launchAppAction ? "control.launch-app"
                : closeAppAction ? "control.close-app"
                : serviceMenuOpenAction ? "control.service-menu-open"
                : serviceMenuLockAction ? "control.service-menu-lock"
                : oledProtectionAction ? "control.oled-protection"
                : pictureModeAction ? "control.picture-mode"
                : energySavingAction ? "control.energy-saving"
                : backlightAction ? "control.backlight"
                : standbyLightAction ? "control.standby-light"
                : logoLightAction ? "control.logo-light"
                : screenShiftAction ? "control.screen-shift"
                : logoDimmingAction ? "control.logo-dimming"
                : alwaysReadyAction ? "control.always-on"
                : alwaysReadyScreenAction ? "control.always-ready-screen"
                : alwaysReadyOffStartAction ? "control.always-on-off-start"
                : wakeOnLanAction ? "control.wake-on-lan"
                : lgLogoAction ? "control.lg-logo"
                : lgSettingAction ? "control.lg-setting"
                : sleepTimerAction ? "control.sleep-timer"
                : quickBootAction ? "control.quick-boot"
                : deviceDetectionAction ? "control.device-detection"
                : powerTimerAction ? "control.power-timer"
                : screenOffAction ? "control.screen-off" : "control.screen-on";
            const std::string resource = volumeAction ? "audio-volume"
                : muteAction ? "audio-mute"
            : inputAction || launchUrlAction || launchAppAction || closeAppAction ||
                    serviceMenuOpenAction
                    ? "application-manager"
                : pictureModeAction || energySavingAction || backlightAction ||
                          standbyLightAction || logoLightAction || screenShiftAction ||
                          logoDimmingAction || alwaysReadyAction ||
                          alwaysReadyScreenAction || alwaysReadyOffStartAction ||
                          wakeOnLanAction || lgLogoAction || lgSettingAction ||
                          soundOutputAction || serviceMenuLockAction ||
                          oledProtectionAction ||
                          sleepTimerAction || quickBootAction || deviceDetectionAction ||
                          powerTimerAction
                    ? "system-settings"
                : screenOffAction || screenOnAction ? "tv-screen" : "control";
            service::MuteRoute muteRoute = service::MuteRoute::SetMuted;
            if (muteAction) {
                LunaReply current;
                if (waitForLuna(luna_, "com.webos.service.audio/master/getVolume",
                                Json::object(), current))
                    muteRoute = service::controlMuteRoute(
                        current.response["volumeStatus"], mute);
                if (muteRoute == service::MuteRoute::AlreadySet) {
                    reply = current;
                    answered = true;
                    succeeded = true;
                } else if (muteRoute == service::MuteRoute::RemoteKey) {
                    Json keyRequest = Json::object();
                    keyRequest.set("keyCode", Json::numeric(113));
                    answered = command(policyAction,
                                       "com.webos.service.networkinput/test/sendKeyCode",
                                       keyRequest, resource, false, reply);
                    succeeded = answered && reply.response["returnValue"].boolean();
                    if (!succeeded)
                        muteRoute = service::MuteRoute::SetMuted;
                }
            }
            if (muteRoute == service::MuteRoute::SetMuted) {
                answered = command(policyAction, uri, requestPayload, resource,
                                   powerOffAction || powerOnAction, reply);
                succeeded = answered && reply.response["returnValue"].boolean();
            }
            if (sleepTimerAction && !succeeded) {
                // Writing the sleepTimer setting does not start LG's countdown
                // on webOS 11.2; it is kept for a TV whose agent lacks the method.
                Json settingRequest = Json::object();
                settingRequest.set("category", Json::text("time"));
                Json settings = Json::object();
                settings.set("sleepTimer", Json::text(sleepTimer));
                settingRequest.set("settings", settings);
                answered = command(policyAction,
                                   "com.webos.service.settings/setSystemSettings",
                                   settingRequest, resource, false, reply);
                succeeded = answered && reply.response["returnValue"].boolean();
            }
        }
        if ((succeeded && (screenShiftAction || logoDimmingAction)) ||
            (oledProtectionAction && oledProtectionWriteAttempted) ||
            (refresherAction && refresherWriteAttempted))
            invalidateOledCareCache();
    }
    const bool usesSetVolume = volumeAction ||
                               (volumeStepAction && step != 1 && step != -1);
    if ((usesSetVolume || muteAction) && answered &&
        service::volumeScenarioUnsupported(reply.response)) {
        statsCollector()->noteVolumeRefused();
        if (nodeFreeStart()) {
            // Node's answer to a refused volume change: not ok, nothing more.
            (void)exchange.respond(200,
                                   {{"Content-Type", "application/json"},
                                    {"Cache-Control", "no-store"},
                                    {"X-Content-Type-Options", "nosniff"}},
                                   "{\"ok\":false}");
            return;
        }
        if (logger_)
            logger_->info("control: audio request delegated for unsupported output scenario");
        (void)proxy_.forwardBufferedBody(exchange, body);
        return;
    }

    if (logger_) {
        const std::string description = volumeAction ? "volume " + std::to_string(target)
            : volumeStepAction ? "volume step " + std::to_string(step)
            : muteAction ? std::string("mute ") + (mute ? "enabled" : "disabled")
            : powerOffAction ? "power off"
            : powerOnAction ? "power on"
            : soundOutputAction ? "sound output " + soundOutput
            : inputAction ? "input " + inputAppId
            : launchUrlAction ? "launch URL " + launchUrl
            : launchAppAction ? "launch app " + requestPayload["id"].string()
            : closeAppAction ? "close app " + closeAppId
            : serviceMenuOpenAction ? "service menu " +
                    service::controlServiceMenuTarget(payload["value"])
            : serviceMenuLockAction ? std::string("service menu lock ") +
                    (serviceMenuLockTarget ? "on" : "off")
            : oledProtectionAction ? std::string("OLED protection ") +
                    oledProtectionKey + (oledProtectionEnabled ? " on" : " off")
            : refresherScheduleAction ? "OLED pixel refresher schedule"
            : refresherCancelAction ? "OLED pixel refresher cancel"
            : toastAction ? "toast"
            : homeKeyAction ? "remote Home"
            : remoteKeyAction ? "remote key code " + std::to_string(remoteKeyCode)
            : playbackAction ? "media key code " +
                    std::to_string(playbackKeyCode)
            : pictureModeAction ? "picture mode " + pictureMode
            : energySavingAction ? "energy saving " + energySaving
            : backlightAction ? "backlight " + std::to_string(backlight)
            : standbyLightAction ? std::string("standby light ") +
                    (service::controlIndicatorLightTarget(payload["value"]) ? "on" : "off")
            : logoLightAction ? std::string("logo light ") +
                    (service::controlIndicatorLightTarget(payload["value"]) ? "on" : "off")
            : screenShiftAction ? std::string("screen shift ") +
                    (service::controlIndicatorLightTarget(payload["value"]) ? "on" : "off")
            : logoDimmingAction ? "logo dimming " + logoDimming
            : alwaysReadyAction ? std::string("always-on ") +
                    (service::controlIndicatorLightTarget(payload["value"]) ? "on" : "off")
            : alwaysReadyScreenAction ? std::string("always-ready screen ") +
                    (service::controlIndicatorLightTarget(payload["value"]) ? "on" : "off")
            : alwaysReadyOffStartAction ? "always-on nightly start " +
                    std::to_string(alwaysReadyOffStartHour)
            : wakeOnLanAction ? std::string("wake-on-LAN ") +
                    (service::controlIndicatorLightTarget(payload["value"]) ? "on" : "off")
            : lgLogoAction ? std::string("LG logo display ") +
                    (service::controlIndicatorLightTarget(payload["value"]) ? "on" : "off")
            : lgSettingAction ? "LG setting " + lgSetting.id
            : sleepTimerAction ? "sleep timer " + sleepTimer
            : quickBootAction ? std::string("quick boot ") +
                    (service::controlIndicatorLightTarget(payload["value"]) ? "on" : "off")
            : deviceDetectionAction ? std::string("device detection ") +
                    (service::controlIndicatorLightTarget(payload["value"]) ? "on" : "off")
            : powerTimerAction ? "power timer " + powerTimer.timer
            : screenOffAction ? "screen off" : "screen on";
        logger_->info("control: " + description +
                      (succeeded ? " applied" : " refused or unavailable"));
    }
    if (succeeded || (oledProtectionAction && oledProtectionWriteAttempted))
        invalidateLgSettingsCache();
    if (succeeded && lgSettingAction)
        rememberHeldSetting(lgSetting);
    if (succeeded || ((remoteKeyAction || homeKeyAction || sleepTimerAction || quickBootAction || deviceDetectionAction ||
                       lgSettingAction) && answered) ||
        (oledProtectionAction && oledProtectionWriteAttempted) ||
        (refresherAction && refresherWriteAttempted)) {
        if (succeeded) invalidatePrivacyCache();
        Json invalidation = Json::object();
        invalidation.set("type", Json::text("invalidate"));
        invalidation.set("group", Json::text("control"));
        std::string error;
        if (!proxy_.requestNodeState(invalidation, error, 1000) && logger_)
            logger_->warning("control: could not invalidate Node's caches" +
                             (error.empty() ? std::string() : ": " + error));
    }

    Json response = Json::object();
    response.set("ok", Json::flag(succeeded));
    if ((powerOffAction || powerOnAction) && !succeeded && !actionError.empty())
        response.set("error", Json::text(actionError));
    if (launchUrlAction && !succeeded && !reply.response["errorText"].string().empty())
        response.set("error", Json::text(reply.response["errorText"].string()));
    if (serviceMenuLockAction && !succeeded)
        response.set("error", Json::text(actionError));
    if (oledProtectionAction && !succeeded)
        response.set("error", Json::text(actionError));
    if (toastAction && !succeeded) {
        const std::string error = reply.response["errorText"].string().empty()
            ? reply.error : reply.response["errorText"].string();
        if (!error.empty())
            response.set("error", Json::text(error));
    }
    if (serviceMenuOpenAction)
        response.set("menu", Json::text(
            service::controlServiceMenuTarget(payload["value"])));
    if (serviceMenuLockAction && serviceMenuLockWriteSucceeded) {
        Json state = Json::object();
        state.set("ok", Json::flag(true));
        state.set("app", Json::flag(serviceMenuAppPresent(systemRoot_)));
        state.set("lockable", Json::flag(serviceMenuLockStateAvailable));
        state.set("locked", serviceMenuLockStateAvailable
            ? Json::flag(serviceMenuLockFlag.isBoolean() &&
                         serviceMenuLockFlag.boolean())
            : Json());
        state.set("writable", Json::flag(config_.allowControl));
        response.set("state", state);
    }
    if (oledProtectionWriteAttempted && answered &&
        reply.response["returnValue"].boolean())
        response.set("state", oledProtectionState);
    (void)exchange.respond(200,
                           {{"Content-Type", "application/json; charset=utf-8"},
                            {"Cache-Control", "no-store"},
                            {"X-Content-Type-Options", "nosniff"}},
                           response.dump());
}

void HttpFrontDoor::clearAdCookiesControl(HttpExchange &exchange) const {
    const auto respond = [&exchange](const Json &response) {
        (void)exchange.respond(200,
                               {{"Content-Type", "application/json; charset=utf-8"},
                                {"Cache-Control", "no-store"},
                                {"X-Content-Type-Options", "nosniff"}},
                               response.dump());
    };
    const auto invalidateNodeCaches = [this]() {
        invalidatePrivacyCache();
        Json invalidation = Json::object();
        invalidation.set("type", Json::text("invalidate"));
        invalidation.set("group", Json::text("control"));
        std::string error;
        if (!proxy_.requestNodeState(invalidation, error, 1000) && logger_)
            logger_->warning("control: could not invalidate Node's caches" +
                             (error.empty() ? std::string() : ": " + error));
    };

    if (service::privacyServiceWouldStart(systemRoot_, procRoot_,
                                          "com.webos.service.admanager")) {
        Json response = Json::object();
        response.set("ok", Json::flag(false));
        response.set("error", Json::text(
            say::msg("srv.privacy.adStopped", "LG’s advertising service is not running, and this would start it.")));
        respond(response);
        return;
    }

    LunaReply reply;
    const CommandPolicyContext context = controlPolicyContext(config_);
    const bool answered = waitForCommandPolicyLuna(
        luna_, commandPolicy_, context, "control.clear-ad-cookies",
        "com.webos.service.admanager/inactivateCookies", Json::object(),
        "ad-manager", false, reply);
    const bool succeeded = answered &&
        !(reply.response["returnValue"].isBoolean() &&
          !reply.response["returnValue"].boolean());
    invalidateNodeCaches();
    if (logger_)
        logger_->info(std::string("control: clear ad cookies ") +
                      (succeeded ? "applied" : "refused or unavailable"));
    Json response = Json::object();
    response.set("ok", Json::flag(succeeded));
    respond(response);
}

void HttpFrontDoor::resetAdIdControl(HttpExchange &exchange) const {
    const auto respond = [&exchange](const Json &response) {
        (void)exchange.respond(200,
                               {{"Content-Type", "application/json; charset=utf-8"},
                                {"Cache-Control", "no-store"},
                                {"X-Content-Type-Options", "nosniff"}},
                               response.dump());
    };
    if (service::privacyServiceWouldStart(systemRoot_, procRoot_,
                                          "com.webos.service.admanager")) {
        Json response = Json::object();
        response.set("ok", Json::flag(false));
        response.set("error", Json::text(
            say::msg("srv.privacy.adStopped", "LG’s advertising service is not running, and this would start it.")));
        respond(response);
        return;
    }

    LunaReply before;
    const bool readBefore = waitForLuna(
        luna_, "com.webos.service.admanager/getAdid", Json::object(), before);
    const Json previousValue = before.response["IFA"];
    const std::string previousId = readBefore &&
        service::javascriptTruthy(previousValue)
        ? service::javascriptString(previousValue) : std::string();

    LunaReply reset;
    const CommandPolicyContext context = controlPolicyContext(config_);
    const bool resetAnswered = waitForCommandPolicyLuna(
        luna_, commandPolicy_, context, "control.reset-ad-id",
        "com.webos.service.admanager/resetIFA", Json::object(),
        "ad-manager", false, reset);

    LunaReply after;
    const bool readAfter = waitForLuna(
        luna_, "com.webos.service.admanager/getAdid", Json::object(), after);
    const Json currentValue = after.response["IFA"];
    const std::string currentId = readAfter &&
        service::javascriptTruthy(currentValue)
        ? service::javascriptString(currentValue) : std::string();
    invalidateNodeControlCaches();

    const bool succeeded = resetAnswered &&
        !(reset.response["returnValue"].isBoolean() &&
          !reset.response["returnValue"].boolean());
    Json response = Json::object();
    response.set("ok", Json::flag(succeeded));
    response.set("changed", Json::flag(!previousId.empty() && !currentId.empty() &&
                                        previousId != currentId));
    if (logger_)
        logger_->info(std::string("control: reset advertising ID ") +
                      (succeeded ? "applied" : "refused or unavailable"));
    respond(response);
}

void HttpFrontDoor::setLimitAdTrackingControl(HttpExchange &exchange,
                                              const Json &value) const {
    const bool enabled = (value.isBoolean() && value.boolean()) ||
        (value.isString() && (value.string() == "on" || value.string() == "true"));
    const auto respond = [&exchange](const Json &response) {
        (void)exchange.respond(200,
                               {{"Content-Type", "application/json; charset=utf-8"},
                                {"Cache-Control", "no-store"},
                                {"X-Content-Type-Options", "nosniff"}},
                               response.dump());
    };
    const auto fail = [&respond](const std::string &error) {
        Json response = Json::object();
        response.set("ok", Json::flag(false));
        response.set("error", Json::text(error));
        respond(response);
    };
    const auto invalidateNodeCaches = [this]() {
        invalidatePrivacyCache();
        Json invalidation = Json::object();
        invalidation.set("type", Json::text("invalidate"));
        invalidation.set("group", Json::text("control"));
        std::string error;
        if (!proxy_.requestNodeState(invalidation, error, 1000) && logger_)
            logger_->warning("control: could not invalidate Node's caches" +
                             (error.empty() ? std::string() : ": " + error));
    };
    const auto readLimitTracking = [this](Json &settings) {
        Json request = Json::object();
        request.set("category", Json::text("general"));
        Json keys = Json::array();
        keys.add(Json::text("lmt"));
        request.set("keys", keys);
        LunaReply reply;
        if (!waitForLuna(luna_, "com.webos.settingsservice/getSystemSettings",
                         request, reply) || !reply.response["settings"].isObject())
            return false;
        settings = reply.response["settings"];
        return true;
    };

    std::unique_lock<std::mutex> settingsLock(systemSettingsControlMutex_);
    Json settings;
    if (!readLimitTracking(settings) || !settings["lmt"].valid()) {
        fail(say::msg("srv.privacy.lmt.none", "This TV has no Limit ad tracking setting."));
        return;
    }

    Json writeRequest = Json::object();
    writeRequest.set("category", Json::text("general"));
    Json changedSettings = Json::object();
    changedSettings.set("lmt", Json::text(enabled ? "on" : "off"));
    writeRequest.set("settings", changedSettings);
    LunaReply writeReply;
    const CommandPolicyContext context = controlPolicyContext(config_);
    const bool answered = waitForCommandPolicyLuna(
        luna_, commandPolicy_, context, "control.limit-ad-tracking",
        "com.webos.settingsservice/setSystemSettings", writeRequest,
        "system-settings", false, writeReply);
    const bool wrote = answered && writeReply.response["returnValue"].isBoolean() &&
        writeReply.response["returnValue"].boolean();
    if (!wrote) {
        settingsLock.unlock();
        const std::string error = writeReply.response["errorText"].string();
        fail(error.empty() ? "the TV would not change it" : error);
        if (logger_)
            logger_->info(std::string("control: limit ad tracking ") +
                          (enabled ? "on" : "off") + " refused or unavailable");
        return;
    }

    bool now = false;
    if (service::privacyServiceWouldStart(systemRoot_, procRoot_,
                                          "com.webos.service.admanager")) {
        Json verifiedSettings;
        if (readLimitTracking(verifiedSettings)) {
            std::string current = service::javascriptString(verifiedSettings["lmt"]);
            std::transform(current.begin(), current.end(), current.begin(),
                           [](unsigned char character) {
                               return static_cast<char>(std::tolower(character));
                           });
            now = current == "on";
        }
    } else {
        LunaReply adManagerReply;
        if (waitForLuna(luna_, "com.webos.service.admanager/getAdid",
                        Json::object(), adManagerReply)) {
            std::string current = service::javascriptString(adManagerReply.response["LMT"]);
            std::transform(current.begin(), current.end(), current.begin(),
                           [](unsigned char character) {
                               return static_cast<char>(std::tolower(character));
                           });
            now = current == "on";
        }
    }
    settingsLock.unlock();
    invalidateNodeCaches();
    const bool applied = now == enabled;
    if (logger_)
        logger_->info(std::string("control: limit ad tracking ") +
                      (enabled ? "on" : "off") +
                      (applied ? " applied" : " refused or unavailable"));

    Json response = Json::object();
    response.set("ok", Json::flag(applied));
    if (applied) {
        response.set("limitTracking", Json::flag(now));
    } else {
        response.set("error", Json::text(say::msg("srv.notTaken", "the setting did not take")));
    }
    respond(response);
}

void HttpFrontDoor::invalidateNodeControlCaches() const {
    invalidatePrivacyCache();
    Json invalidation = Json::object();
    invalidation.set("type", Json::text("invalidate"));
    invalidation.set("group", Json::text("control"));
    std::string error;
    if (!proxy_.requestNodeState(invalidation, error, 1000) && logger_)
        logger_->warning("control: could not invalidate Node's caches" +
                         (error.empty() ? std::string() : ": " + error));
}

void HttpFrontDoor::setAdBlockCustom(HttpExchange &exchange) const {
    const HttpRequest &request = exchange.request();
    if (request.method != "POST") {
        sendSetupError(exchange, 405, "method not allowed");
        return;
    }
    if (!setupJsonContentType(request)) {
        sendSetupError(exchange, 415, "Content-Type must be application/json");
        return;
    }
    if (!config_.allowControl) {
        sendSetupError(exchange, 403, "controls disabled in config");
        return;
    }
    if (!adBlockManager_ || !commandPolicy_) {
        sendSetupError(exchange, 502, "native ad-block service is unavailable");
        return;
    }
    if (!exchange.setBodyLimit(4 * 1024 * 1024)) {
        sendSetupError(exchange, 413, "request body too large", true);
        return;
    }
    std::string body;
    char buffer[4096];
    for (;;) {
        const int count = exchange.readBody(buffer, sizeof(buffer));
        if (count == 0)
            break;
        if (count < 0) {
            sendSetupError(exchange, exchange.bodyLimitExceeded() ? 413 : 400,
                           exchange.bodyLimitExceeded() ? "request body too large"
                                                        : "invalid request body",
                           true);
            return;
        }
        body.append(buffer, static_cast<size_t>(count));
    }
    if (exceedsUtf16CodeUnitLimit(body, 1048576)) {
        sendSetupError(exchange, 413, "request body too large", true);
        return;
    }
    const Json payload = Json::parse(body);
    if (!payload.isObject()) {
        sendSetupError(exchange, 400, "malformed JSON");
        return;
    }

    CommandPolicySpec localCommand;
    localCommand.action = "privacy.adblock-custom";
    localCommand.uri = "native/hosts-table/custom";
    localCommand.timeout = std::chrono::milliseconds(3000);
    localCommand.resource = "hosts-table";
    const CommandPolicyContext context = controlPolicyContext(config_);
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
        invalidateNodeControlCaches();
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
    (void)exchange.respond(status,
                           {{"Content-Type", "application/json; charset=utf-8"},
                            {"Cache-Control", "no-store"},
                            {"X-Content-Type-Options", "nosniff"}},
                           operationResult.dump());
}

Json HttpFrontDoor::applyConsentChange(const std::string &key,
                                       bool enabled) const {
    const auto failure = [](const std::string &error) {
        Json response = Json::object();
        response.set("ok", Json::flag(false));
        response.set("error", Json::text(error));
        return response;
    };
    if (key.empty()) return failure("no consent flag named");

    std::string root = systemRoot_.empty() ? "/" : systemRoot_;
    if (root[root.size() - 1] != '/') root.push_back('/');
    const std::string mappingPath = root + "var/palm/license/eulaInfoNetwork.json";
    std::ifstream mappingFile(mappingPath.c_str(), std::ios::in | std::ios::binary);
    std::string mappingText;
    if (mappingFile)
        mappingText.assign(std::istreambuf_iterator<char>(mappingFile),
                           std::istreambuf_iterator<char>());
    const Json groups = service::privacyConsentGroups(Json::parse(mappingText));
    if (!service::privacyConsentSettable(key, groups))
        return failure(key + " is not changeable from here");

    Json readFlagsRequest = Json::object();
    Json flagKeys = Json::array();
    flagKeys.add(Json::text("eulaStatus"));
    readFlagsRequest.set("keys", flagKeys);
    LunaReply flagsReply;
    if (!waitForLuna(luna_, "com.webos.settingsservice/getSystemSettings",
                     readFlagsRequest, flagsReply) ||
        !flagsReply.response["settings"]["eulaStatus"].isObject())
        return failure(say::msg("srv.consent.readFailed", "could not read the consent flags"));
    const Json flags = flagsReply.response["settings"]["eulaStatus"];

    Json readDocumentsRequest = Json::object();
    Json documentKeys = Json::array();
    documentKeys.add(Json::text("eulaInfoNetwork"));
    readDocumentsRequest.set("keys", documentKeys);
    LunaReply documentsReply;
    if (!waitForLuna(luna_, "com.webos.settingsservice/getSystemSettings",
                     readDocumentsRequest, documentsReply) ||
        !documentsReply.response["settings"]["eulaInfoNetwork"]["eulaList"].isArray())
        return failure(say::msg("srv.consent.docsFailed", "could not read the agreement documents"));
    const Json documents = documentsReply.response["settings"]["eulaInfoNetwork"];

    const service::PrivacyConsentPlan plan = service::planPrivacyConsent(
        key, enabled, flags, documents, groups);
    if (!plan.valid) return failure(plan.error);
    if (!plan.changed) {
        invalidateNodeControlCaches();
        Json response = Json::object();
        response.set("ok", Json::flag(true));
        response.set("key", Json::text(key));
        response.set("enabled", Json::flag(enabled));
        response.set("changed", Json::flag(false));
        return response;
    }

    Json update = Json::object();
    update.set("eulaInfoNetwork", plan.documents);
    update.set("eulaStatus", plan.flags);
    Json writeRequest = Json::object();
    writeRequest.set("settings", update);
    LunaReply writeReply;
    const CommandPolicyContext context = controlPolicyContext(config_);
    const bool answered = waitForCommandPolicyLuna(
        luna_, commandPolicy_, context, "control.consent",
        "com.webos.settingsservice/setSystemSettings", writeRequest,
        "system-settings", false, writeReply);
    invalidateNodeControlCaches();
    if (!answered || !service::javascriptTruthy(writeReply.response["returnValue"])) {
        const std::string error = writeReply.response["errorText"].string();
        return failure(error.empty() ? "the TV refused the change" : error);
    }

    Json verifyRequest = Json::object();
    verifyRequest.set("keys", flagKeys);
    LunaReply verifyReply;
    (void)waitForLuna(luna_, "com.webos.settingsservice/getSystemSettings",
                      verifyRequest, verifyReply);
    const Json current = verifyReply.response["settings"]["eulaStatus"][key];
    const bool applied = current.isBoolean() && current.boolean() == enabled;
    if (logger_)
        logger_->info("privacy: consent " + key + (enabled ? " enabled" : " disabled") +
                      (applied ? "" : " (accepted but not applied)"));

    Json response = Json::object();
    response.set("ok", Json::flag(applied));
    if (!applied) {
        response.set("error", Json::text(say::msg("srv.notApplied", "the TV accepted the change without applying it")));
    } else {
        response.set("key", Json::text(key));
        response.set("enabled", Json::flag(enabled));
        response.set("changed", Json::flag(true));
        response.set("alsoChanged", Json::numeric(plan.alsoChanged));
    }
    return response;
}

void HttpFrontDoor::setConsentControl(HttpExchange &exchange, const Json &value) const {
    const Json requestedKey = value["key"];
    const std::string key = service::javascriptTruthy(requestedKey)
        ? service::javascriptString(requestedKey) : std::string();
    const Json requestedEnabled = value["enabled"];
    const bool enabled = (requestedEnabled.isBoolean() && requestedEnabled.boolean()) ||
        (requestedEnabled.isString() && requestedEnabled.string() == "true");
    std::unique_lock<std::mutex> settingsLock(systemSettingsControlMutex_);
    const Json response = applyConsentChange(key, enabled);
    settingsLock.unlock();
    (void)exchange.respond(200,
                           {{"Content-Type", "application/json; charset=utf-8"},
                            {"Cache-Control", "no-store"},
                            {"X-Content-Type-Options", "nosniff"}},
                           response.dump());
}

void HttpFrontDoor::setAcrControl(HttpExchange &exchange, const Json &value) const {
    const bool enabled = (value.isBoolean() && value.boolean()) ||
        (value.isString() && (value.string() == "on" || value.string() == "ON" ||
                              value.string() == "true"));
    std::unique_lock<std::mutex> settingsLock(systemSettingsControlMutex_);

    Json liveReadRequest = Json::object();
    liveReadRequest.set("category", Json::text("option"));
    Json liveKeys = Json::array();
    liveKeys.add(Json::text("livePlus"));
    liveReadRequest.set("keys", liveKeys);
    LunaReply liveReadReply;
    const bool liveRead = waitForLuna(
        luna_, "com.webos.service.settings/getSystemSettings",
        liveReadRequest, liveReadReply);
    const bool hasLivePlus = liveRead &&
        liveReadReply.response["settings"].has("livePlus");
    bool livePlusWritten = false;
    if (hasLivePlus) {
        Json liveSettings = Json::object();
        liveSettings.set("livePlus", Json::text(enabled ? "on" : "off"));
        Json liveWriteRequest = Json::object();
        liveWriteRequest.set("category", Json::text("option"));
        liveWriteRequest.set("settings", liveSettings);
        LunaReply liveWriteReply;
        const CommandPolicyContext context = controlPolicyContext(config_);
        livePlusWritten = waitForCommandPolicyLuna(
            luna_, commandPolicy_, context, "control.acr-live-plus",
            "com.webos.service.settings/setSystemSettings", liveWriteRequest,
            "system-settings", false, liveWriteReply) &&
            service::javascriptTruthy(liveWriteReply.response["returnValue"]);
    }

    std::string root = systemRoot_.empty() ? "/" : systemRoot_;
    if (root[root.size() - 1] != '/') root.push_back('/');
    std::ifstream acrBinary(root + "usr/sbin/acr2", std::ios::in | std::ios::binary);
    std::string acrText;
    if (acrBinary)
        acrText.assign(std::istreambuf_iterator<char>(acrBinary),
                       std::istreambuf_iterator<char>());
    std::vector<std::string> consentKeys;
    const char *const candidates[] = {"acrAllowed", "acrOnAllowed"};
    for (const char *candidate : candidates)
        if (acrText.find(candidate) != std::string::npos)
            consentKeys.push_back(candidate);
    if (consentKeys.empty()) consentKeys.push_back("acrAllowed");

    bool flagSucceeded = false;
    unsigned alsoChanged = 0;
    for (const std::string &key : consentKeys) {
        const Json result = applyConsentChange(key, enabled);
        if (!result["ok"].boolean()) continue;
        flagSucceeded = true;
        if (result["alsoChanged"].isNumber())
            alsoChanged += static_cast<unsigned>(result["alsoChanged"].number());
    }
    settingsLock.unlock();

    Json response = Json::object();
    response.set("ok", Json::flag(hasLivePlus ? livePlusWritten : flagSucceeded));
    response.set("alsoChanged", Json::numeric(alsoChanged));
    if (logger_)
        logger_->info(std::string("control: ACR ") + (enabled ? "on" : "off") +
                      (response["ok"].boolean() ? " applied" : " refused or unavailable"));
    (void)exchange.respond(200,
                           {{"Content-Type", "application/json; charset=utf-8"},
                            {"Cache-Control", "no-store"},
                            {"X-Content-Type-Options", "nosniff"}},
                           response.dump());
}

// Every ad and promotion switch the TV reports, written together: the dashboards' master switch.
// One write per LG category, since the switches sit in three of them.
void HttpFrontDoor::setLgAdsControl(HttpExchange &exchange, const Json &value) const {
    const bool enabled = value.isBoolean() ? value.boolean() : value["on"].boolean();
    const std::vector<std::string> sections = {"promotions"};
    std::unique_lock<std::mutex> settingsLock(systemSettingsControlMutex_);
    unsigned written = 0;
    bool failed = false;
    for (const std::string &category : service::lgSettingsCategories(sections)) {
        Json readRequest = Json::object();
        readRequest.set("category", Json::text(category));
        Json keys = Json::array();
        for (const std::string &key : service::lgSettingsKeys(category, sections))
            keys.add(Json::text(key));
        readRequest.set("keys", keys);
        LunaReply readReply;
        if (!waitForLuna(luna_, "com.webos.service.settings/getSystemSettings", readRequest, readReply)) {
            failed = true;
            continue;
        }
        Json settings = Json::object();
        unsigned reported = 0;
        for (const Json &key : keys.items())
            if (readReply.response["settings"].has(key.string())) {
                settings.set(key.string(), Json::text(enabled ? "on" : "off"));
                ++reported;
            }
        if (!reported)
            continue; // this TV has none of this category's switches
        Json writeRequest = Json::object();
        writeRequest.set("category", Json::text(category));
        writeRequest.set("settings", settings);
        LunaReply writeReply;
        const CommandPolicyContext context = controlPolicyContext(config_);
        if (waitForCommandPolicyLuna(luna_, commandPolicy_, context, "control.lg-ads",
                                     "com.webos.service.settings/setSystemSettings", writeRequest,
                                     "system-settings", false, writeReply) &&
            service::javascriptTruthy(writeReply.response["returnValue"]))
            written += reported;
        else
            failed = true;
    }
    settingsLock.unlock();
    invalidateLgSettingsCache();
    // The TV's Privacy page reads /api/privacy, which keeps the settings rows for 20 s of its own.
    invalidatePrivacyCache();
    Json response = Json::object();
    response.set("ok", Json::flag(!failed && written > 0));
    response.set("written", Json::numeric(written));
    if (logger_)
        logger_->info(std::string("control: LG ads ") + (enabled ? "on" : "off") + ", " +
                      std::to_string(written) + " settings written");
    (void)exchange.respond(200,
                           {{"Content-Type", "application/json; charset=utf-8"},
                            {"Cache-Control", "no-store"},
                            {"X-Content-Type-Options", "nosniff"}},
                           response.dump());
}

void HttpFrontDoor::setPiccapControl(HttpExchange &exchange,
                                     const Json &value) const {
    const auto respond = [&exchange](bool succeeded, const std::string &error) {
        Json response = Json::object();
        response.set("ok", Json::flag(succeeded));
        if (!succeeded && !error.empty())
            response.set("error", Json::text(error));
        (void)exchange.respond(200,
                               {{"Content-Type", "application/json; charset=utf-8"},
                                {"Cache-Control", "no-store"},
                                {"X-Content-Type-Options", "nosniff"}},
                               response.dump());
    };

    if (!service::piccapInstalled(systemRoot_) ||
        !service::piccapSupportedWebos(systemRoot_)) {
        respond(false, say::msg("srv.piccap.unavailable", "PicCap is not available"));
        return;
    }

    std::lock_guard<std::mutex> commandLock(piccapControlMutex_);
    LunaReply status;
    const bool statusAnswered = waitForLuna(
        luna_, "org.webosbrew.piccap.service/status", Json::object(), status);
    const Json statusResult = status.response["returnValue"];
    const bool available = statusAnswered &&
        !(statusResult.isBoolean() && !statusResult.boolean()) &&
        status.response["isRunning"].isBoolean();
    if (!available) {
        if (logger_)
            logger_->info("control: PicCap capture unavailable");
        respond(false, say::msg("srv.piccap.unavailable", "PicCap is not available"));
        return;
    }

    const bool turnOn = service::controlIndicatorLightTarget(value);
    const std::string verb = turnOn ? "start" : "stop";
    const std::string uri = "org.webosbrew.piccap.service/" + verb;
    LunaReply commandReply;
    const CommandPolicyContext policyContext = controlPolicyContext(config_);
    const bool answered = waitForCommandPolicyLuna(
        luna_, commandPolicy_, policyContext, "control.piccap." + verb, uri,
        Json::object(), "piccap", false, commandReply);
    const bool succeeded = answered &&
        commandReply.response["returnValue"].isBoolean() &&
        commandReply.response["returnValue"].boolean();

    // PicCap changes its capture state asynchronously; preserve the legacy
    // settle delay and status refresh after either an accepted or refused call.
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    LunaReply refreshedStatus;
    (void)waitForLuna(luna_, "org.webosbrew.piccap.service/status",
                      Json::object(), refreshedStatus);

    std::string error;
    if (!succeeded) {
        error = commandReply.response["errorText"].string();
        if (error.empty())
            error = commandReply.response["errorCode"].string();
        if (error.empty())
            error = commandReply.error;
        if (error.empty())
            error = say::msg("srv.piccap.refused", "PicCap refused the request");
    }
    if (logger_)
        logger_->info("control: PicCap capture " + verb +
                      (succeeded ? " applied" : " refused or unavailable"));
    respond(succeeded, error);
}

void HttpFrontDoor::handleHdmiSeen(HttpExchange &exchange) const {
    const HttpRequest &request = exchange.request();
    if (!loopbackRequest(request) || proxySecret_.empty() ||
        !tokenMatchesConstantTime(request.header("x-cleantv-proxy-secret"), proxySecret_) ||
        !request.header("x-cleantv-original-remote").empty()) {
        sendSetupError(exchange, 403, "native HDMI observation required", true);
        return;
    }
    if (request.method != "POST") {
        sendSetupError(exchange, 405, "method not allowed");
        return;
    }
    if (!setupJsonContentType(request)) {
        sendSetupError(exchange, 415, "Content-Type must be application/json");
        return;
    }
    Json payload;
    if (!readSetupPayload(exchange, payload))
        return;
    const Json diagnostics = payload["diag"];
    if (!diagnostics.isObject()) {
        sendSetupError(exchange, 400, "invalid HDMI diagnostics");
        return;
    }
    std::string error;
    bool recorded = false;
    {
        std::lock_guard<std::mutex> lock(hdmiSeenMutex_);
        recorded = recordHdmiSeen(hdmiSeenPath_, diagnostics, &error);
    }
    if (!recorded) {
        if (logger_)
            logger_->warning("hdmi_seen: " + error);
        sendSetupError(exchange, 500, "could not persist HDMI diagnostics");
        return;
    }
    (void)exchange.respond(204,
                           {{"Cache-Control", "no-store"},
                            {"X-Content-Type-Options", "nosniff"}},
                           "");
}

void HttpFrontDoor::handleMqttForget(HttpExchange &exchange) const {
    const HttpRequest &request = exchange.request();
    if (!loopbackRequest(request) || proxySecret_.empty() ||
        !tokenMatchesConstantTime(request.header("x-cleantv-proxy-secret"), proxySecret_) ||
        !request.header("x-cleantv-original-remote").empty()) {
        sendSetupError(exchange, 403, "native MQTT forget required", true);
        return;
    }
    if (request.method != "POST") {
        sendSetupError(exchange, 405, "method not allowed");
        return;
    }
    // Nothing to clear without a native client; Node then has nothing to wait for.
    const size_t cleared = mqttForget_ ? mqttForget_() : 0;
    Json body = Json::object();
    body.set("ok", Json::flag(true));
    body.set("cleared", Json::numeric(static_cast<double>(cleared)));
    (void)exchange.respond(200,
                           {{"Content-Type", "application/json; charset=utf-8"},
                            {"Cache-Control", "no-store"},
                            {"X-Content-Type-Options", "nosniff"}},
                           body.dump());
}

void HttpFrontDoor::handleLastApp(HttpExchange &exchange) const {
    const HttpRequest &request = exchange.request();
    if (!loopbackRequest(request) || proxySecret_.empty() ||
        !tokenMatchesConstantTime(request.header("x-cleantv-proxy-secret"), proxySecret_) ||
        !request.header("x-cleantv-original-remote").empty()) {
        sendSetupError(exchange, 403, "native last app observation required", true);
        return;
    }
    if (request.method != "POST") {
        sendSetupError(exchange, 405, "method not allowed");
        return;
    }
    if (!setupJsonContentType(request)) {
        sendSetupError(exchange, 415, "Content-Type must be application/json");
        return;
    }
    Json payload;
    if (!readSetupPayload(exchange, payload))
        return;
    std::string error;
    if (!validateLastAppSnapshot(payload, &error)) {
        sendSetupError(exchange, 400, error.empty() ? "invalid last app snapshot" : error);
        return;
    }
    bool recorded = false;
    {
        std::lock_guard<std::mutex> lock(lastAppMutex_);
        recorded = recordLastApp(lastAppPath_, payload, &error);
    }
    if (!recorded) {
        if (logger_)
            logger_->warning("last_app: " + error);
        sendSetupError(exchange, 500, "could not persist last app snapshot");
        return;
    }
    (void)exchange.respond(204,
                           {{"Cache-Control", "no-store"},
                            {"X-Content-Type-Options", "nosniff"}},
                           "");
}

void HttpFrontDoor::handleInstalledApps(HttpExchange &exchange) const {
    const HttpRequest &request = exchange.request();
    if (!loopbackRequest(request) || proxySecret_.empty() ||
        !tokenMatchesConstantTime(request.header("x-cleantv-proxy-secret"), proxySecret_) ||
        !request.header("x-cleantv-original-remote").empty()) {
        sendSetupError(exchange, 403, "native installed-app access required", true);
        return;
    }
    if (request.method != "POST") {
        sendSetupError(exchange, 405, "method not allowed");
        return;
    }
    if (!setupJsonContentType(request)) {
        sendSetupError(exchange, 415, "Content-Type must be application/json");
        return;
    }
    if (!exchange.setBodyLimit(1024)) {
        sendSetupError(exchange, 413, "request body too large", true);
        return;
    }
    Json payload;
    if (!readSetupPayload(exchange, payload)) return;
    if (!payload.isObject() || !payload.keys().empty()) {
        sendSetupError(exchange, 400, "empty installed-app request expected");
        return;
    }

    LunaReply reply;
    if (!waitForLuna(luna_, "com.webos.applicationManager/listApps",
                     Json::object(), reply)) {
        sendSetupError(exchange, 502, "installed-app list is unavailable");
        return;
    }
    const Json rows = reply.response["apps"].isArray()
        ? reply.response["apps"] : reply.response["launchPoints"];
    if (!rows.isArray()) {
        sendSetupError(exchange, 502, "installed-app list is unavailable");
        return;
    }

    Json apps = Json::array();
    for (const Json &item : rows.items()) {
        if (!item["id"].isString() || item["id"].string().empty()) continue;
        Json app = Json::object();
        app.set("id", item["id"]);
        app.set("version", item["version"].isString()
            ? item["version"] : Json::text(""));
        apps.add(app);
    }
    Json response = Json::object();
    response.set("ok", Json::flag(true));
    response.set("apps", apps);
    (void)exchange.respond(200,
                           {{"Content-Type", "application/json; charset=utf-8"},
                            {"Cache-Control", "no-store"},
                            {"X-Content-Type-Options", "nosniff"}},
                           response.dump());
}

void HttpFrontDoor::sendAppIcon(HttpExchange &exchange) const {
    const HttpRequest &request = exchange.request();
    std::string appId;
    if (!uniqueQueryParameter(request.query, "id", appId)) {
        (void)exchange.respond(404, {{"Content-Type", "application/json"}},
                              "{\"ok\":false,\"error\":\"icon not found\"}");
        return;
    }
    // own=1 is the app's own art, as it ships, for a screen that composes it on the app's colour
    // (the Apps tab); without it the themed icon from the pack, where the pack has one.
    std::string own;
    const bool ownArt = uniqueQueryParameter(request.query, "own", own) && own == "1";
    const service::AppIconFile icon =
        service::readAppIcon(appId, systemRoot_, ownArt ? std::string() : assetsRoot_);
    if (!icon.found) {
        (void)exchange.respond(404, {{"Content-Type", "application/json"}},
                              "{\"ok\":false,\"error\":\"icon not found\"}");
        return;
    }

    const std::string cacheControl = "public, max-age=86400";
    if (request.header("if-none-match") == icon.etag) {
        (void)exchange.respond(304, {{"ETag", icon.etag},
                                     {"Cache-Control", cacheControl}}, "");
        return;
    }
    const std::vector<HttpHeader> headers = {
        {"Content-Type", "image/png"},
        {"Cache-Control", cacheControl},
        {"ETag", icon.etag}
    };
    if (!exchange.beginResponse(200, headers, static_cast<long long>(icon.bytes.size())))
        return;
    if (request.method == "GET" && !icon.bytes.empty())
        (void)exchange.writeBody(icon.bytes.data(), icon.bytes.size());
    (void)exchange.finishResponse();
}

/*
 * Opens a Home tile or a feed result using the native catalogue, metadata and
 * launch services. A device opens its HDMI input; nothing is sent to the
 * device or a receiver. Managed LG Home escape releases the native takeover
 * and launches LG Home; standalone mode remains with Node.
 */
void HttpFrontDoor::handleLanIcon(HttpExchange &exchange) const {
    const HttpRequest &request = exchange.request();
    const std::string prefix = "/icons/";
    const std::string suffix = ".png";
    if ((request.method != "GET" && request.method != "HEAD") ||
        request.uri.compare(0, prefix.size(), prefix) != 0 ||
        request.uri.size() <= prefix.size() + suffix.size() ||
        request.uri.compare(request.uri.size() - suffix.size(), suffix.size(), suffix) != 0) {
        (void)exchange.respond(404, {{"Content-Type", "text/plain"}}, "not found");
        return;
    }
    const std::string appId = request.uri.substr(
        prefix.size(), request.uri.size() - prefix.size() - suffix.size());
    const service::AppIconFile icon = service::readAppIcon(appId, systemRoot_, assetsRoot_);
    if (!icon.found) {
        (void)exchange.respond(404, {{"Content-Type", "text/plain"}}, "not found");
        return;
    }
    const std::string cacheControl = "public, max-age=86400";
    if (request.header("if-none-match") == icon.etag) {
        (void)exchange.respond(304, {{"ETag", icon.etag},
                                     {"Cache-Control", cacheControl}}, "");
        return;
    }
    const std::vector<HttpHeader> headers = {
        {"Content-Type", "image/png"},
        {"Cache-Control", cacheControl},
        {"ETag", icon.etag}
    };
    if (!exchange.beginResponse(200, headers, static_cast<long long>(icon.bytes.size())))
        return;
    if (request.method == "GET" && !icon.bytes.empty())
        (void)exchange.writeBody(icon.bytes.data(), icon.bytes.size());
    (void)exchange.finishResponse();
}

void HttpFrontDoor::handle(HttpExchange &exchange) const {
    const HttpRequest &request = exchange.request();
    // A dashboard in another language says so on its requests (ui/i18n.js), and
    // the JSON it gets back has its messages translated. The logs stay English.
    if (request.uri.compare(0, 5, "/api/") == 0 && request.uri != "/api/logs")
        exchange.setResponseLanguage(say::requestedLanguage(request.header("x-cleantv-lang")));
    dispatch(exchange);
    // A write the TV accepted makes the next stats read fresh and drops every
    // cached Luna read, as controls.js does after each control; a forwarded
    // write counts too, as the Node side cannot reach this collector.
    const int status = exchange.responseStatus();
    if (request.method != "GET" && request.method != "HEAD" && request.method != "OPTIONS" &&
        status >= 200 && status < 300 && request.uri.compare(0, 10, "/_internal") != 0)
        invalidateStatsAfterWrite();
}

void HttpFrontDoor::invalidateStatsAfterWrite() const {
    statsWrites_.fetch_add(1, std::memory_order_acq_rel);
    statsCollector()->clearCache();
    statsCollector()->forget({});
}

void HttpFrontDoor::noteInstalledAppsChanged() const { statsCollector()->forgetInstalledApps(); }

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
        (void)exchange.respond(403,
                               {{"Content-Type", "application/json"},
                                {"Cache-Control", "no-store"},
                                {"X-Content-Type-Options", "nosniff"}},
                               "{\"ok\":false,\"error\":\"loopback only\"}");
        return;
    }
    if (request.uri == "/_internal/devtools") {
        setNativeDevtools(exchange);
        return;
    }
    if (request.uri == "/_internal/hdmi-seen") {
        handleHdmiSeen(exchange);
        return;
    }
    if (request.uri == "/_internal/last-app") {
        handleLastApp(exchange);
        return;
    }
    if (request.uri == "/_internal/mqtt/forget") {
        handleMqttForget(exchange);
        return;
    }
    if (request.uri == "/api/caps") {
        Json caps = nativeCapabilities(config_, version_, dataRoot_, request.remoteAddress,
                                       request.header("host"), localIpv4Address());
        (void)exchange.respond(200,
                               {{"Content-Type", "application/json"},
                                {"Cache-Control", "no-store"},
                                {"X-Content-Type-Options", "nosniff"},
                                {"Referrer-Policy", "no-referrer"}},
                               caps.dump());
        return;
    }
    if (request.uri == "/api/update") {
        if (request.method == "GET" || request.method == "HEAD") {
            sendMetricsJson(exchange, serverStatus().dump());
        } else {
            sendSetupError(exchange, 405, "GET only");
        }
        return;
    }
    if (request.uri == "/api/oledcare" &&
        (request.method == "GET" || request.method == "HEAD")) {
        sendOledCare(exchange);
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
            sendSetupError(exchange, 405, "method not allowed");
        return;
    }
    if (request.uri == "/api/prometheus/metrics" &&
        (request.method == "GET" || request.method == "HEAD")) {
        const Json prometheusConfig = currentConfigDocument()["prometheus"];
        if (!prometheusConfig["enabled"].isBoolean() ||
            !prometheusConfig["enabled"].boolean()) {
            (void)exchange.respond(404,
                                   {{"Content-Type", "application/json"},
                                    {"Cache-Control", "no-store"},
                                    {"X-Content-Type-Options", "nosniff"}},
                                   "{\"ok\":false,\"error\":\"not found\"}");
            return;
        }
        const Json system = withStatsWindows(service::collectSystem(systemRoot_, dataRoot_), "stats");
        std::string response;
        std::string error;
        Json stats, syslog, ntp, watch;
        if (proxy_.requestNodeStats(system, false, response, error, true)) {
            const Json enriched = Json::parse(response);
            if (!enriched["stats"].isObject()) {
                (void)exchange.respond(502,
                                       {{"Content-Type", "application/json; charset=utf-8"},
                                        {"Cache-Control", "no-store"},
                                        {"X-Content-Type-Options", "nosniff"}},
                                       "{\"ok\":false,\"error\":\"invalid telemetry response\"}");
                return;
            }
            stats = enriched["stats"];
            syslog = enriched["syslog"];
            ntp = enriched["ntp"];
            watch = enriched["watch"];
        } else {
            // No Node to ask, as on a TV: the readings /api/stats serves, and the state of
            // the modules Node held.
            stats = statsCollector()->collect(system);
            if (!stats["ok"].boolean()) {
                (void)exchange.respond(502,
                                       {{"Content-Type", "application/json; charset=utf-8"},
                                        {"Cache-Control", "no-store"},
                                        {"X-Content-Type-Options", "nosniff"}},
                                       "{\"ok\":false,\"error\":\"native service unavailable\"}");
                return;
            }
            if (syslogStatus_) syslog = syslogStatus_();
            if (ntpStatus_) ntp = ntpStatus_();
            if (historyRecorder_ && historyRecorder_->status()["enabled"].boolean())
                watch = historyRecorder_->totals(0, std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::system_clock::now().time_since_epoch()).count());
        }
        const std::string rendered = service::renderPrometheus(stats, version_, syslog, ntp, watch);
        (void)exchange.respond(200,
                               {{"Content-Type", "text/plain; version=0.0.4; charset=utf-8"},
                                {"Cache-Control", "no-store"},
                                {"X-Content-Type-Options", "nosniff"}},
                               rendered);
        return;
    }
    if (request.uri == "/api/stats" &&
        (request.method == "GET" || request.method == "HEAD")) {
        std::string fast;
        const char *nativeStatsEnabled = std::getenv("TVWEB_NATIVE_STATS");
        const bool statsNative = nativeStatsEnabled && std::string(nativeStatsEnabled) == "1";
        const bool wantsEarly = queryParameter(request.query, "fast", fast) && fast == "1";
        if (wantsEarly && !statsNative) {
            (void)proxy_.forward(exchange);
            return;
        }

        Json system = service::collectSystem(systemRoot_, dataRoot_);
        // A fixed snapshot in place of the procfs read, for the comparison with Node.
        if (const char *fixture = std::getenv("TVWEB_STATS_SYSTEM_JSON")) {
            std::ifstream file(fixture);
            std::string contents((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
            const Json given = Json::parse(contents);
            if (given.isObject()) system = given;
        }
        if (!system["ok"].isBoolean() || !system["ok"].boolean()) {
            sendMetricsJson(exchange, system.dump());
            return;
        }
        std::string response;
        std::string error;
        std::string with;
        const bool withSettings = queryParameter(request.query, "with", with) &&
                                  with == "settings";
        std::string reader = "stats";
        std::string requestedReader;
        if (queryParameter(request.query, "reader", requestedReader) &&
            requestedReader == "publish") {
            if (!loopbackRequest(request)) {
                (void)exchange.respond(403,
                                       {{"Content-Type", "application/json"},
                                        {"Cache-Control", "no-store"},
                                        {"X-Content-Type-Options", "nosniff"}},
                                       "{\"ok\":false,\"error\":\"publish reader is TV-local\"}");
                return;
            }
            reader = "publish";
        }
        const Json systemWithWindows = withStatsWindows(system, reader);
        // Built here when switched on (TVWEB_NATIVE_STATS=1): the dashboard's whole
        // picture of the TV without Node, held to the answers recorded from the legacy server by the stats goldens.
        if (statsNative) {
            if (wantsEarly) {
                const Json early = statsCollector()->early(systemWithWindows);
                if (early.valid()) {
                    sendMetricsJson(exchange, early.dump());
                    return;
                }
            }
            Json stats = statsCollector()->collect(systemWithWindows);
            // PicCap's row, where the app is installed and answering.
            const Json piccapCapture = piccapStatus()->read();
            if (piccapCapture.isObject()) {
                Json copy = Json::object();
                for (const std::string &key : stats.keys()) copy.set(key, stats[key]);
                copy.set("piccapCapture", piccapCapture);
                stats = copy;
            }
            if (withSettings && stats["ok"].boolean()) {
                const Json settingsData = collectLgSettingsData({"sound", "hdmi", "devices"});
                const Json settingsResponse = service::lgSettingsResponse(
                    {"sound", "hdmi", "devices"}, settingsData["settings"], settingsData["descriptions"],
                    settingsData["dimensions"], lgSettingsInputNames());
                Json copy = Json::object();
                for (const std::string &key : stats.keys()) copy.set(key, stats[key]);
                copy.set("lgSettings", settingsResponse["rows"]);
                stats = copy;
            }
            sendMetricsJson(exchange, stats.dump());
            return;
        }
        if (!proxy_.requestNodeStats(systemWithWindows, withSettings, response, error)) {
            (void)exchange.respond(502,
                                   {{"Content-Type", "application/json; charset=utf-8"},
                                    {"Cache-Control", "no-store"},
                                    {"X-Content-Type-Options", "nosniff"}},
                                   "{\"ok\":false,\"error\":\"native service unavailable\"}");
            return;
        }
        sendMetricsJson(exchange, response);
        return;
    }
    if (request.uri == "/api/history" && request.method == "POST" && historyRecorder_) {
        if (!config_.allowControl) {
            sendSetupError(exchange, 403, "controls disabled in config");
            return;
        }
        if (!sameOriginRequest(request)) {
            sendSetupError(exchange, 403, "cross-origin request refused");
            return;
        }
        Json payload;
        if (!readSetupPayload(exchange, payload)) return;
        const std::string action = payload["action"].string();
        std::string error;
        bool ok = false;
        if (action == "enabled" && payload["enabled"].isBoolean())
            ok = historyRecorder_->setEnabled(payload["enabled"].boolean(), &error);
        else if (action == "clear")
            ok = historyRecorder_->clear(&error);
        else {
            sendSetupError(exchange, 400, "invalid history action");
            return;
        }
        Json response = historyRecorder_->status();
        response.set("ok", Json::flag(ok));
        if (!ok) response.set("error", Json::text(error.empty() ? "history operation failed" : error));
        (void)exchange.respond(ok ? 200 : 500,
                               {{"Content-Type", "application/json"},
                                {"Cache-Control", "no-store"},
                                {"X-Content-Type-Options", "nosniff"}},
                               response.dump());
        return;
    }

    if (request.uri == "/api/history" &&
        (request.method == "GET" || request.method == "HEAD")) {
        long days = 35;
        std::string rawDays;
        if (queryParameter(request.query, "days", rawDays) && !rawDays.empty()) {
            char *end = nullptr;
            errno = 0;
            const long parsed = std::strtol(rawDays.c_str(), &end, 10);
            if (end != rawDays.c_str() && errno != ERANGE && parsed >= 1 && parsed <= 400)
                days = parsed;
        }
        const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::system_clock::now().time_since_epoch())
                                  .count();
        const int64_t fromMs = nowMs - static_cast<int64_t>(days) * 86400000LL;
        Json overlay;
        std::string error;
        if (historyRecorder_) {
            overlay = historyRecorder_->overlay(fromMs, nowMs);
            // Node still resolves installed-app display names for its HA and
            // dashboard compatibility consumers. The daemon remains the only
            // source of recorded hours and current playback state.
            Json titleOverlay;
            std::string titleError;
            if (proxy_.requestNodeHistoryOverlay(fromMs, nowMs, overlay["ids"],
                                                titleOverlay, titleError) &&
                titleOverlay["titles"].isObject()) {
                Json titles = overlay["titles"];
                for (const std::string &key : titleOverlay["titles"].keys()) {
                    if (titleOverlay["titles"][key].isString())
                        titles.set(key, titleOverlay["titles"][key]);
                }
                overlay.set("titles", titles);
            }
        } else if (!proxy_.requestNodeHistoryOverlay(fromMs, nowMs, Json(), overlay, error)) {
            Json failure = Json::object();
            failure.set("ok", Json::flag(false));
            failure.set("error", Json::text("native history is unavailable"));
            (void)exchange.respond(502,
                                   {{"Content-Type", "application/json"},
                                    {"Cache-Control", "no-store"},
                                    {"X-Content-Type-Options", "nosniff"}},
                                   failure.dump());
            return;
        }
        Json response;
        if (!service::queryHistory(dataRoot_ + "/history", fromMs, nowMs,
                                   overlay, response, error)) {
            Json failure = Json::object();
            failure.set("ok", Json::flag(false));
            failure.set("error", Json::text(error));
            (void)exchange.respond(500,
                                   {{"Content-Type", "application/json"},
                                    {"Cache-Control", "no-store"},
                                    {"X-Content-Type-Options", "nosniff"}},
                                   failure.dump());
            return;
        }
        sendMetricsJson(exchange, response.dump());
        return;
    }
    if (request.uri == "/api/processes" &&
        (request.method == "GET" || request.method == "HEAD")) {
        sendProcessMetrics(exchange, allProcessesRequested(request.query), procRoot_);
        return;
    }
    if (request.uri == "/api/logs" &&
        (request.method == "GET" || request.method == "HEAD")) {
        sendLogs(exchange);
        return;
    }
    if (request.uri == "/api/hdmi" &&
        (request.method == "GET" || request.method == "HEAD")) {
        sendHdmiInputs(exchange);
        return;
    }
    if (request.uri == "/api/lgsettings" &&
        (request.method == "GET" || request.method == "HEAD")) {
        sendLgSettings(exchange);
        return;
    }
    if (request.uri == "/api/cpu" &&
        (request.method == "GET" || request.method == "HEAD")) {
        sendMetricsJson(exchange, collectCpuMetrics());
        return;
    }
    if (request.uri == "/api/settings" && request.method == "GET") {
        sendDashboardSettings(exchange);
        return;
    }
    if (request.uri == "/api/settings" && request.method == "POST") {
        setDashboardSettings(exchange);
        return;
    }
    if (request.uri == "/api/adblock/export") {
        if (request.method != "GET" && request.method != "HEAD") {
            sendSetupError(exchange, 405, "method not allowed");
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
            sendSetupError(exchange, 400, "format must be hosts, pihole or adguard");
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
    // Read-only routes answered here. Node replied to every method with the same
    // body; no client sends another, so a wrong method now gets a plain 405.
    static const char *const kReadOnlyRoutes[] = {
        "/api/cpu", "/api/processes", "/api/hdmi", "/api/logs", "/api/stats",
        "/api/lgsettings", "/api/oledcare",
    };
    for (const char *route : kReadOnlyRoutes) {
        if (request.uri == route) {
            sendSetupError(exchange, 405, "GET only");
            return;
        }
    }
    // Every route in the manifest is answered above, so a path that gets here is
    // one nothing serves. Node answers it with a 404 too; with no Node to ask the
    // daemon gives that 404 itself.
    if (nodeFreeStart()) {
        sendSetupError(exchange, 404, "not found");
        return;
    }
    (void)proxy_.forward(exchange);
}
} // namespace daemon
} // namespace cleantv
