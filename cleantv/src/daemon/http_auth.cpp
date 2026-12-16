#include "daemon/http_auth.hpp"
#include "core/text.hpp"
#include <arpa/inet.h>
#include <cctype>
#include <netinet/in.h>

namespace cleantv {
namespace daemon {
bool isLoopbackPeer(const std::string &address) {
    return address == "127.0.0.1" || address == "::1" ||
           address == "::ffff:127.0.0.1" || address == "0:0:0:0:0:0:0:1";
}

std::string normalizedHostName(const std::string &header) {
    std::string host = header;
    if (!host.empty() && host[0] == '[') {
        const size_t closing = host.find(']');
        if (closing == std::string::npos)
            return std::string();
        const std::string suffix = host.substr(closing + 1);
        if (!suffix.empty() && suffix[0] != ':')
            return std::string();
        for (size_t index = 1; index < suffix.size(); ++index) {
            if (!std::isdigit(static_cast<unsigned char>(suffix[index])))
                return std::string();
        }
        host = host.substr(1, closing - 1);
    } else {
        const size_t colon = host.rfind(':');
        if (colon != std::string::npos && host.find(':') == colon)
            host.erase(colon);
    }
    host = lower(host);
    if (!host.empty() && host.back() == '.')
        host.pop_back();
    return host;
}

bool loopbackHostName(const std::string &hostHeader) {
    const std::string host = normalizedHostName(hostHeader);
    if (host == "localhost")
        return true;
    struct in_addr v4 = {};
    if (inet_pton(AF_INET, host.c_str(), &v4) == 1)
        return (ntohl(v4.s_addr) >> 24) == 127;
    struct in6_addr v6 = {};
    return inet_pton(AF_INET6, host.c_str(), &v6) == 1 && IN6_IS_ADDR_LOOPBACK(&v6);
}

bool loopbackRequest(const std::string &remoteAddress, const std::string &hostHeader) {
    return isLoopbackPeer(remoteAddress) && loopbackHostName(hostHeader);
}

bool loopbackRequest(const HttpRequest &request) {
    return loopbackRequest(request.remoteAddress, request.header("host"));
}

} // namespace daemon
} // namespace cleantv
