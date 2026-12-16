#include "daemon/http_frontdoor.hpp"
#include "core/json.hpp"
#include "core/text.hpp"
#include "daemon/http_auth.hpp"
#include "daemon/http_csrf.hpp"
#include "daemon/tv_core.hpp"
#include <string>
#include <vector>

namespace cleantv {
namespace daemon {
namespace {
const std::vector<HttpHeader> kJsonHeaders = {
    {"Content-Type", "application/json; charset=utf-8"},
    {"Cache-Control", "no-store"},
    {"X-Content-Type-Options", "nosniff"}};

void sendJson(HttpExchange &exchange, int status, const Json &body) {
    (void)exchange.respond(status, kJsonHeaders, body.dump());
}

void sendJsonError(HttpExchange &exchange, int status, const std::string &message,
                   bool closeConnection = false) {
    std::vector<HttpHeader> headers = kJsonHeaders;
    if (closeConnection) headers.push_back({"Connection", "close"});
    (void)exchange.respond(status, headers, CoreAnswer::error(status, message).body.dump());
}

void sendAnswer(HttpExchange &exchange, const CoreAnswer &answer) {
    sendJson(exchange, answer.status, answer.body);
}

// The answers the TV app reads for its own pages, which also name no referrer.
void sendPageJson(HttpExchange &exchange, const Json &body) {
    (void)exchange.respond(200,
                           {{"Content-Type", "application/json"},
                            {"Cache-Control", "no-store"},
                            {"X-Content-Type-Options", "nosniff"},
                            {"Referrer-Policy", "no-referrer"}},
                           body.dump());
}

bool jsonContentType(const HttpRequest &request) {
    return lower(request.header("content-type")).compare(0, 16, "application/json") == 0;
}

// The request body, read whole. False, with the error answered, when it is over
// byteLimit bytes or unreadable.
bool readRequestBody(HttpExchange &exchange, size_t byteLimit, std::string &body) {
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
    return true;
}

bool readJsonBody(HttpExchange &exchange, size_t byteLimit, Json &payload) {
    std::string body;
    if (!readRequestBody(exchange, byteLimit, body)) return false;
    payload = Json::parse(body);
    return true;
}
} // namespace

HttpFrontDoor::HttpFrontDoor(const TvCore &core, std::string assetsRoot)
    : core_(core), staticAssets_(std::move(assetsRoot)) {}

void HttpFrontDoor::handle(HttpExchange &exchange) const {
    const HttpRequest &request = exchange.request();
    // A write the TV accepted makes the next stats read fresh and drops every
    // cached Luna read. It is done before the answer goes out: a client that
    // reads the stats as soon as the answer arrives would otherwise get the
    // ones from before the write.
    if (request.method != "GET" && request.method != "HEAD" && request.method != "OPTIONS")
        exchange.beforeResponse([this](int status) {
            if (status >= 200 && status < 300) core_.invalidateStatsAfterWrite();
        });
    dispatch(exchange);
}

void HttpFrontDoor::dispatch(HttpExchange &exchange) const {
    const HttpRequest &request = exchange.request();
    const bool read = request.method == "GET" || request.method == "HEAD";
    // The server is the TV app's alone, on 127.0.0.1 with no token. A request
    // must come from the TV and name a loopback host, so a web page whose own
    // name has been pointed at 127.0.0.1 is refused as well.
    if (!loopbackRequest(request)) {
        sendJsonError(exchange, 403, "loopback only");
        return;
    }
    Json payload;
    if (request.uri == "/api/caps") {
        sendPageJson(exchange, core_.capabilities());
        return;
    }
    if (request.uri == "/api/privacy") {
        sendJson(exchange, 200, core_.privacyReport());
        return;
    }
    if (request.uri == "/api/bluetooth" && read) {
        sendJson(exchange, 200, core_.bluetoothReport());
        return;
    }
    if (request.uri == "/api/services" && read) {
        sendJson(exchange, 200, core_.backgroundServicesReport());
        return;
    }
    if (request.uri == "/api/services/toggle" && request.method == "POST") {
        if (!jsonContentType(request)) {
            sendJsonError(exchange, 415, "Content-Type must be application/json");
            return;
        }
        if (rejectCrossSitePost(exchange) || !readJsonBody(exchange, 8192, payload)) return;
        sendAnswer(exchange, core_.setBackgroundService(payload));
        return;
    }
    if (request.uri == "/api/updates") {
        if (read) {
            sendJson(exchange, 200, core_.updateBlockReport());
        } else if (request.method == "POST") {
            if (rejectCrossSitePost(exchange)) return;
            if (!core_.updateBlockAvailable()) {
                sendJsonError(exchange, 503, "the update block is not running");
                return;
            }
            if (!readJsonBody(exchange, 1024, payload)) return;
            sendAnswer(exchange, core_.setUpdateBlock(payload));
        } else {
            sendJsonError(exchange, 405, "method not allowed");
        }
        return;
    }
    if (request.uri == "/api/settings" && request.method == "GET") {
        sendPageJson(exchange, core_.settingsReport());
        return;
    }
    if (request.uri == "/api/settings" && request.method == "POST") {
        // The body type is checked before the origin; the shared guard keeps that
        // order and the manifest's declared CSRF rule in one place.
        if (rejectCrossSitePost(exchange) || !readJsonBody(exchange, 8192, payload)) return;
        sendAnswer(exchange, core_.saveSettings(payload));
        return;
    }
    if (rejectCrossSitePost(exchange))
        return;
    if (request.uri == "/api/adblock/custom" && request.method == "POST") {
        if (!jsonContentType(request)) {
            sendJsonError(exchange, 415, "Content-Type must be application/json");
            return;
        }
        if (!core_.adBlockCustomAvailable()) {
            sendJsonError(exchange, 502, "native ad-block service is unavailable");
            return;
        }
        if (!readJsonBody(exchange, 1048576, payload)) return;
        sendAnswer(exchange, core_.setAdBlockCustom(payload));
        return;
    }
    if (request.uri == "/api/control" && request.method == "POST") {
        if (!readJsonBody(exchange, 4096, payload)) return;
        if (!payload.isObject() && !payload.isArray()) {
            sendJsonError(exchange, 400, "malformed JSON");
            return;
        }
        sendJson(exchange, 200, core_.runControl(payload));
        return;
    }
    if (staticAssets_.handle(exchange))
        return;
    // Every route in the manifest is answered above.
    sendJsonError(exchange, 404, "not found");
}
} // namespace daemon
} // namespace cleantv
