#include "daemon/http_csrf.hpp"
#include <algorithm>
#include <string>

namespace cleantv {
namespace daemon {
namespace {
enum class ContentTypeRule { JsonPrefix };

struct GuardedRoute {
    const char *path;
    ContentTypeRule contentType;
};

// The POST routes the daemon serves that change something; all take JSON.
const GuardedRoute kGuardedRoutes[] = {
    {"/api/services/toggle", ContentTypeRule::JsonPrefix},
    {"/api/settings", ContentTypeRule::JsonPrefix},
    {"/api/control", ContentTypeRule::JsonPrefix},
    {"/api/adblock/custom", ContentTypeRule::JsonPrefix},
    {"/api/updates", ContentTypeRule::JsonPrefix},
};

const GuardedRoute *guardedRoute(const std::string &path) {
    for (const GuardedRoute &route : kGuardedRoutes) {
        if (path == route.path)
            return &route;
    }
    return nullptr;
}

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character) {
        return static_cast<char>(character >= 'A' && character <= 'Z' ? character + ('a' - 'A')
                                                                      : character);
    });
    return value;
}

bool validContentType(ContentTypeRule rule, const std::string &header) {
    (void)rule;
    return lower(header).compare(0, 16, "application/json") == 0;
}

bool sameOrigin(const HttpRequest &request) {
    const std::string origin = request.header("origin");
    if (origin.empty())
        return true;
    std::string originHost = origin;
    if (origin.compare(0, 7, "http://") == 0)
        originHost.erase(0, 7);
    else if (origin.compare(0, 8, "https://") == 0)
        originHost.erase(0, 8);
    return originHost == request.header("host");
}

bool sendRefusal(HttpExchange &exchange, int status, const std::string &message) {
    const std::string body = "{\"ok\":false,\"error\":\"" + message + "\"}";
    return exchange.respond(status,
                            {{"Content-Type", "application/json; charset=utf-8"},
                             {"Cache-Control", "no-store"},
                             {"X-Content-Type-Options", "nosniff"},
                             {"Connection", "close"}},
                            body);
}
} // namespace

bool rejectCrossSitePost(HttpExchange &exchange) {
    const HttpRequest &request = exchange.request();
    if (request.method != "POST")
        return false;
    const GuardedRoute *route = guardedRoute(request.uri);
    if (!route)
        return false;

    if (!validContentType(route->contentType, request.header("content-type"))) {
        (void)sendRefusal(exchange, 415, "Content-Type must be application/json");
        return true;
    }
    if (!sameOrigin(request)) {
        (void)sendRefusal(exchange, 403, "cross-origin request refused");
        return true;
    }
    return false;
}
} // namespace daemon
} // namespace cleantv
