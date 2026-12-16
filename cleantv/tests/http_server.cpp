#include "daemon/http_server.hpp"
#include "daemon/child_process.hpp"
#include "daemon/http_auth.hpp"
#include "daemon/http_caps.hpp"
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <netinet/in.h>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace cleantv::daemon;
using cleantv::Json;

namespace {
void check(bool condition, const std::string &message) {
    if (!condition)
        throw std::runtime_error(message);
}

int connectTo(unsigned short port) {
    const int socketFd = socket(AF_INET, SOCK_STREAM, 0);
    if (socketFd < 0)
        throw std::runtime_error("could not create a test socket");
    timeval timeout;
    timeout.tv_sec = 3;
    timeout.tv_usec = 0;
    (void)setsockopt(socketFd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    sockaddr_in address;
    std::memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(socketFd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0) {
        close(socketFd);
        throw std::runtime_error("could not connect to the embedded HTTP server");
    }
    return socketFd;
}

unsigned long long maximumRssBytes() {
    rusage usage;
    if (getrusage(RUSAGE_SELF, &usage) != 0)
        throw std::runtime_error("could not read process peak RSS");
#if defined(__APPLE__)
    return static_cast<unsigned long long>(usage.ru_maxrss);
#else
    return static_cast<unsigned long long>(usage.ru_maxrss) * 1024;
#endif
}

bool closesWithin(int socketFd, int timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    char bytes[1024];
    while (std::chrono::steady_clock::now() < deadline) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   deadline - std::chrono::steady_clock::now())
                                   .count();
        pollfd descriptor;
        descriptor.fd = socketFd;
        descriptor.events = POLLIN | POLLHUP | POLLERR;
        descriptor.revents = 0;
        const int ready = poll(&descriptor, 1, static_cast<int>(remaining));
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready <= 0)
            return false;
        const ssize_t count = recv(socketFd, bytes, sizeof(bytes), 0);
        if (count == 0)
            return true;
        if (count < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
            return true;
    }
    return false;
}

unsigned short unusedPort() {
    const int socketFd = socket(AF_INET, SOCK_STREAM, 0);
    if (socketFd < 0)
        throw std::runtime_error("could not allocate a test port");
    sockaddr_in address;
    std::memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(socketFd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0) {
        close(socketFd);
        throw std::runtime_error("could not reserve a test port");
    }
    socklen_t length = sizeof(address);
    if (getsockname(socketFd, reinterpret_cast<sockaddr *>(&address), &length) != 0) {
        close(socketFd);
        throw std::runtime_error("could not read the reserved test port");
    }
    const unsigned short port = ntohs(address.sin_port);
    close(socketFd);
    return port;
}

void sendAll(int socketFd, const std::string &request) {
    size_t offset = 0;
    while (offset < request.size()) {
        const ssize_t count = send(socketFd, request.data() + offset, request.size() - offset, 0);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            throw std::runtime_error("could not write the test request");
        offset += static_cast<size_t>(count);
    }
}

std::string receive(int socketFd, size_t minimumBytes) {
    std::string result;
    char bytes[4096];
    while (result.size() < minimumBytes) {
        const ssize_t count = recv(socketFd, bytes, sizeof(bytes), 0);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            throw std::runtime_error("HTTP response ended early");
        result.append(bytes, static_cast<size_t>(count));
    }
    return result;
}

size_t contentLength(const std::string &headers) {
    const std::string key = "Content-Length: ";
    const size_t start = headers.find(key);
    if (start == std::string::npos)
        return 0;
    return static_cast<size_t>(std::strtoul(headers.c_str() + start + key.size(), nullptr, 10));
}

std::string readResponse(int socketFd) {
    std::string response;
    const size_t headerEndSize = 4;
    for (;;) {
        const size_t end = response.find("\r\n\r\n");
        if (end != std::string::npos) {
            const bool chunked =
                response.substr(0, end).find("Transfer-Encoding: chunked") != std::string::npos;
            if (chunked && response.find("0\r\n\r\n", end + headerEndSize) != std::string::npos)
                return response;
            const size_t expected =
                end + headerEndSize + contentLength(response.substr(0, end + 2));
            if (chunked) {
                response += receive(socketFd, 1);
                continue;
            }
            if (response.size() >= expected)
                return response;
        }
        response += receive(socketFd, 1);
    }
}

std::string get(unsigned short port, const std::string &path, bool keepAlive = false) {
    const int socketFd = connectTo(port);
    try {
        sendAll(socketFd, "GET " + path + " HTTP/1.1\r\nHost: localhost\r\nConnection: " +
                              (keepAlive ? "keep-alive" : "close") + "\r\n\r\n");
        std::string response = readResponse(socketFd);
        close(socketFd);
        return response;
    } catch (...) {
        close(socketFd);
        throw;
    }
}

void testRequestsAndPersistentConnections() {
    HttpServer server;
    HttpServerOptions options;
    options.port = unusedPort();
    options.workerCount = 32;
    options.keepAliveTimeoutMs = 3000;
    options.requestTimeoutMs = 1000;
    std::string error;
    const bool started = server.start(
        options,
        [](HttpExchange &exchange) {
            const HttpRequest &request = exchange.request();
            if (request.uri == "/echo" && request.method == "POST") {
                std::string body;
                char buffer[256];
                while (body.size() < static_cast<size_t>(request.contentLength)) {
                    const int count = exchange.readBody(buffer, sizeof(buffer));
                    if (count <= 0)
                        break;
                    body.append(buffer, static_cast<size_t>(count));
                }
                (void)exchange.respond(200, {{"Content-Type", "text/plain"}}, body);
            } else if (request.uri == "/limited" && request.method == "POST") {
                bool accepted = exchange.setBodyLimit(5);
                char body[2];
                while (accepted) {
                    const int count = exchange.readBody(body, sizeof(body));
                    if (count == 0)
                        break;
                    if (count < 0) {
                        accepted = false;
                        break;
                    }
                }
                if (!accepted || exchange.bodyLimitExceeded()) {
                    (void)exchange.respond(
                        413, {{"Content-Type", "text/plain"}, {"Connection", "close"}},
                        "too large");
                } else {
                    (void)exchange.respond(200, {{"Content-Type", "text/plain"}}, "accepted");
                }
            } else if (request.uri == "/stream") {
                if (exchange.beginResponse(200, {{"Content-Type", "text/plain"}}, -1)) {
                    (void)exchange.writeBody("A", 1);
                    (void)exchange.writeBody("BC", 2);
                    (void)exchange.finishResponse();
                }
            } else {
                (void)exchange.respond(request.uri == "/health" ? 200 : 404,
                                       {{"Content-Type", "text/plain"}},
                                       request.uri == "/health" ? "ok" : "not found");
            }
        },
        error);
    check(started, "HTTP server failed to start: " + error);
    check(server.boundPort() == options.port, "server should report the bound listener port");

    ChildRunnerOptions launchOptions;
    launchOptions.startupGap = std::chrono::milliseconds(0);
    launchOptions.regularGap = std::chrono::milliseconds(0);
    launchOptions.startupWindow = std::chrono::milliseconds(0);
    ChildProcessRunner childRunner(launchOptions);
    ChildOptions child;
    child.arguments = {"/bin/echo", "runner-survived"};
    const ChildResult childResult = childRunner.run(child);
    check(childResult.succeeded() && childResult.standardOutput == "runner-survived\n",
          "CivetWeb startup must preserve SIGCHLD so the child runner can reap children");

    std::string response = get(server.boundPort(), "/health");
    check(response.find("HTTP/1.1 200 OK") == 0 && response.find("\r\n\r\nok") != std::string::npos,
          "health response did not contain the expected status and body");
    response = get(server.boundPort(), "/a-private-file");
    check(
        response.find("HTTP/1.1 404 Not Found") == 0 &&
            response.find("not found") != std::string::npos,
        "unmapped paths should stay inside the request handler, not fall through to file serving");
    response = get(server.boundPort(), "/stream");
    check(response.find("Transfer-Encoding: chunked") != std::string::npos &&
              response.find("1\r\nA\r\n2\r\nBC\r\n0\r\n\r\n") != std::string::npos,
          "streamed response did not use valid HTTP chunks");

    const int post = connectTo(server.boundPort());
    sendAll(post, "POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 6\r\n"
                  "Connection: close\r\n\r\nhello!");
    response = readResponse(post);
    close(post);
    check(response.find("\r\n\r\nhello!") != std::string::npos,
          "request body reader did not deliver the exact body");

    const std::string multipart = "--boundary\r\nContent-Disposition: form-data; name=\"file\"; "
                                  "filename=\"upload.ipk\"\r\n\r\npkg\r\n--boundary--\r\n";
    const int upload = connectTo(server.boundPort());
    sendAll(upload, "POST /echo HTTP/1.1\r\nHost: localhost\r\n"
                    "Content-Type: multipart/form-data; boundary=boundary\r\nContent-Length: " +
                        std::to_string(multipart.size()) + "\r\nConnection: close\r\n\r\n" +
                        multipart);
    response = readResponse(upload);
    close(upload);
    check(response.find("\r\n\r\n" + multipart) != std::string::npos,
          "multipart request body was not streamed intact");

    const int oversized = connectTo(server.boundPort());
    sendAll(oversized, "POST /limited HTTP/1.1\r\nHost: localhost\r\nContent-Length: 6\r\n"
                       "Connection: close\r\n\r\n123456");
    response = readResponse(oversized);
    close(oversized);
    check(response.find("HTTP/1.1 413") == 0,
          "per-route request body limits should reject an oversized body");

    const int chunkedOversized = connectTo(server.boundPort());
    sendAll(chunkedOversized, "POST /limited HTTP/1.1\r\nHost: localhost\r\n"
                              "Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
                              "6\r\n123456\r\n0\r\n\r\n");
    response = readResponse(chunkedOversized);
    close(chunkedOversized);
    check(response.find("HTTP/1.1 413") == 0,
          "route body limit should also reject an oversized chunked body");

    const int slow = connectTo(server.boundPort());
    sendAll(slow, "GET /health HTTP/1.1\r\nHost:");
    response = get(server.boundPort(), "/health");
    check(response.find("HTTP/1.1 200 OK") == 0,
          "one slow header should not prevent healthy requests from being served");
    check(closesWithin(slow, 2500),
          "incomplete request headers should be closed by the configured timeout");
    close(slow);

    std::vector<int> idle;
    const unsigned long long rssBeforeIdle = maximumRssBytes();
    for (int index = 0; index < 20; ++index) {
        const int socketFd = connectTo(server.boundPort());
        idle.push_back(socketFd);
        sendAll(socketFd,
                "GET /health HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive\r\n\r\n");
        check(readResponse(socketFd).find("HTTP/1.1 200 OK") == 0,
              "one of twenty idle keep-alive connections failed");
    }
    const int afterIdle = connectTo(server.boundPort());
    sendAll(afterIdle, "GET /health HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
    response = readResponse(afterIdle);
    close(afterIdle);
    check(response.find("HTTP/1.1 200 OK") == 0,
          "twenty idle keep-alive clients starved a new request");
    const unsigned long long rssAfterIdle = maximumRssBytes();
    check(rssAfterIdle <= rssBeforeIdle + 16ULL * 1024 * 1024,
          "twenty idle keep-alive clients added more than 16 MiB of peak RSS");
    for (int socketFd : idle)
        close(socketFd);
    server.stop();
    check(!server.running() && server.boundPort() == 0,
          "stopping the HTTP server should release its listener state");
}

void testOptionBounds() {
    HttpServer server;
    HttpServerOptions options;
    options.workerCount = 0;
    std::string error;
    check(!server.start(
              options, [](HttpExchange &) {}, error),
          "zero HTTP worker count should be rejected");
    check(error.find("between 1 and 64") != std::string::npos,
          "HTTP server worker limit should have a clear error");
}

void testNativeCapabilities() {
    char pattern[] = "/tmp/cleantv-caps-XXXXXX";
    char *created = mkdtemp(pattern);
    check(created != nullptr, "could not create native caps test directory");
    const std::string root(created);
    check(!nativeCapabilities("0.118.0", root)["fromHomebrewChannel"].boolean(),
          "native caps must report a missing Homebrew Channel marker");
    {
        std::ofstream homebrew((root + "/.from-homebrew-channel").c_str());
        check(homebrew.good(), "could not create the Homebrew Channel marker");
    }
    const Json caps = nativeCapabilities("0.118.0", root);
    check(caps["ok"].boolean() && caps["version"].string() == "0.118.0" &&
              caps["fromHomebrewChannel"].boolean(),
          "native caps must give the version and the Homebrew Channel marker");
    (void)std::remove((root + "/.from-homebrew-channel").c_str());
    check(rmdir(root.c_str()) == 0, "could not remove native caps test directory");
}

void testLoopbackRequest() {
    HttpRequest requestValue;
    requestValue.remoteAddress = "192.0.2.15";
    requestValue.headers = {{"Host", "127.0.0.1:8080"}};
    check(!loopbackRequest(requestValue), "a request from the network is refused");
    requestValue.remoteAddress = "::ffff:127.0.0.1";
    check(isLoopbackPeer(requestValue.remoteAddress) && loopbackRequest(requestValue),
          "the TV's IPv4-mapped loopback address counts as the TV");
    requestValue.headers = {{"Host", "LocalHost:8080"}};
    check(loopbackRequest(requestValue), "localhost should count as the TV itself");
    requestValue.headers = {{"Host", "evil.example:8080"}};
    check(!loopbackRequest(requestValue),
          "a loopback peer naming another host (DNS rebinding) is refused");
    requestValue.headers.clear();
    check(!loopbackRequest(requestValue), "a loopback peer without a Host is refused");
    check(loopbackHostName("[::1]:8080") && loopbackHostName("127.1.2.3") &&
              loopbackHostName("localhost.") && !loopbackHostName("192.168.1.2") &&
              !loopbackHostName("[::1]x") && !loopbackHostName("localhost.example"),
          "loopback host names are localhost, 127.0.0.0/8 and ::1 only");
}

void testBufferedExchange() {
    HttpRequest request;
    request.method = "POST";
    request.uri = "/api/control";
    request.version = "1.1";
    request.contentLength = 5;
    request.headers.push_back({"Content-Type", "application/json"});
    HttpExchange exchange(request, "hello");
    check(exchange.setBodyLimit(8), "buffered exchange rejected a valid body limit");
    char buffer[8] = {};
    check(exchange.readBody(buffer, 3) == 3 && std::string(buffer, 3) == "hel",
          "buffered exchange did not stream the request body");
    check(exchange.readBody(buffer, sizeof(buffer)) == 2 && std::string(buffer, 2) == "lo",
          "buffered exchange did not return the final request bytes");
    check(exchange.readBody(buffer, sizeof(buffer)) == 0,
          "buffered exchange did not end at the request content length");
    check(exchange.respond(202, {{"Content-Type", "application/json"}}, "{\"ok\":true}"),
          "buffered exchange could not capture a route response");
    check(exchange.responseStatus() == 202 && exchange.responseBody() == "{\"ok\":true}",
          "buffered exchange did not expose its route response");

    request.contentLength = 5;
    HttpExchange oversized(request, "hello");
    check(!oversized.setBodyLimit(4) && oversized.bodyLimitExceeded(),
          "buffered exchange did not reject a body beyond its limit");
}

} // namespace

int main() {
    try {
        testRequestsAndPersistentConnections();
        testOptionBounds();
        testNativeCapabilities();
        testLoopbackRequest();
        testBufferedExchange();
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "native HTTP server test failed: %s\n", error.what());
        return 1;
    }
}
