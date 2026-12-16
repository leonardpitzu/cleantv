#include "daemon/http_auth.hpp"
#include "core/text.hpp"
#include <arpa/inet.h>
#include <cctype>
#include <netinet/in.h>

namespace cleantv {
namespace daemon {
namespace {
int hexValue(char value) {
    if (value >= '0' && value <= '9')
        return value - '0';
    if (value >= 'a' && value <= 'f')
        return value - 'a' + 10;
    if (value >= 'A' && value <= 'F')
        return value - 'A' + 10;
    return -1;
}
} // namespace

bool decodeQueryComponent(const std::string &input, std::string &output) {
    output.clear();
    for (size_t index = 0; index < input.size(); ++index) {
        if (input[index] == '+') {
            output.push_back(' ');
        } else if (input[index] == '%') {
            if (index + 2 >= input.size())
                return false;
            const int high = hexValue(input[index + 1]);
            const int low = hexValue(input[index + 2]);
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
