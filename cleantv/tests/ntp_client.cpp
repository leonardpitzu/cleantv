#include "daemon/child_process.hpp"
#include "daemon/event_loop.hpp"
#include "daemon/logger.hpp"
#include "daemon/luna.hpp"
#include "daemon/ntp_client.hpp"
#include "log_capture.hpp"
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <functional>
#include <stdexcept>
#include <string>
#include <thread>
#include <sys/stat.h>
#include <sys/socket.h>
#include <unistd.h>

#ifndef CLEANTV_FAKE_LUNA_SEND
#error CLEANTV_FAKE_LUNA_SEND must name the fake luna-send executable
#endif

using namespace cleantv;
using namespace cleantv::daemon;

namespace {
void check(bool value, const char *message) {
    if (!value)
        throw std::runtime_error(message);
}

uint32_t read32(const uint8_t *packet, size_t offset) {
    return (static_cast<uint32_t>(packet[offset]) << 24) |
           (static_cast<uint32_t>(packet[offset + 1]) << 16) |
           (static_cast<uint32_t>(packet[offset + 2]) << 8) |
           static_cast<uint32_t>(packet[offset + 3]);
}

void write32(uint8_t *packet, size_t offset, uint32_t value) {
    packet[offset] = static_cast<uint8_t>(value >> 24);
    packet[offset + 1] = static_cast<uint8_t>(value >> 16);
    packet[offset + 2] = static_cast<uint8_t>(value >> 8);
    packet[offset + 3] = static_cast<uint8_t>(value);
}

void writeTimestamp(uint8_t *packet, size_t offset, double milliseconds) {
    const double seconds = std::floor(milliseconds / 1000.0);
    const double fraction = std::floor((milliseconds - seconds * 1000.0) / 1000.0 *
                                       4294967296.0);
    const uint64_t ntpSeconds = static_cast<uint64_t>(static_cast<int64_t>(seconds) +
                                                       2208988800LL);
    write32(packet, offset, static_cast<uint32_t>(ntpSeconds));
    write32(packet, offset + 4, static_cast<uint32_t>(fraction));
}

uint16_t startNtpServer(int &descriptor) {
    descriptor = socket(AF_INET, SOCK_DGRAM, 0);
    if (descriptor < 0)
        throw std::runtime_error("could not create NTP client fixture socket");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(descriptor, reinterpret_cast<sockaddr *>(&address), sizeof(address)) != 0)
        throw std::runtime_error("could not bind NTP client fixture socket");
    socklen_t length = sizeof(address);
    if (getsockname(descriptor, reinterpret_cast<sockaddr *>(&address), &length) != 0)
        throw std::runtime_error("could not read NTP client fixture port");
    return ntohs(address.sin_port);
}

// Answers every request with the time plus 40 ms until told to stop.
void serveNtp(int server, const std::atomic<bool> &stop) {
    timeval timeout{};
    timeout.tv_usec = 50000;
    setsockopt(server, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    while (!stop.load()) {
        uint8_t request[512]{};
        sockaddr_in client{};
        socklen_t clientLength = sizeof(client);
        const ssize_t count = recvfrom(server, request, sizeof(request), 0,
                                       reinterpret_cast<sockaddr *>(&client), &clientLength);
        if (count < 48)
            continue;
        uint8_t reply[48]{};
        reply[0] = static_cast<uint8_t>((4 << 3) | 4);
        reply[1] = 2;
        std::memcpy(reply + 24, request + 40, 8);
        const double unixMs = (static_cast<double>(read32(request + 40, 0)) - 2208988800.0) * 1000.0 +
                              static_cast<double>(read32(request + 40, 4)) / 4294967296.0 * 1000.0 +
                              40.0;
        writeTimestamp(reply, 32, unixMs);
        writeTimestamp(reply, 40, unixMs);
        (void)sendto(server, reply, sizeof(reply), 0, reinterpret_cast<sockaddr *>(&client),
                     clientLength);
    }
}

bool waitFor(const std::function<bool()> &condition) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!condition()) {
        if (std::chrono::steady_clock::now() > deadline)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return true;
}

// The time service accepts the time and the clock stays out: logged, not counted as set, and
// set once the clock takes it. luna-send is a script that answers getSystemTime from a file.
void checkClockNotTaken() {
    int server = -1;
    const uint16_t port = startNtpServer(server);
    std::atomic<bool> stop(false);
    std::thread responder([server, &stop] { serveNtp(server, stop); });

    char directoryTemplate[] = "/tmp/cleantv-ntp-taken-XXXXXX";
    const char *created = mkdtemp(directoryTemplate);
    if (!created)
        throw std::runtime_error("could not create NTP read-back fixture");
    const std::string directory(created);
    const std::string timeFile = directory + "/time.json";
    const std::string script = directory + "/luna-send";
    const auto writeTime = [&timeFile](long utc, const char *source) {
        std::ofstream output(timeFile.c_str(), std::ios::trunc);
        output << "{\"returnValue\":true,\"utc\":" << utc << ",\"systemTimeSource\":\""
               << source << "\"}\n";
    };
    {
        std::ofstream output(script.c_str());
        output << "#!/bin/sh\nfor a in \"$@\"; do case \"$a\" in *getSystemTime) cat '"
               << timeFile << "'; exit 0;; esac; done\necho '{\"returnValue\":true}'\n";
    }
    chmod(script.c_str(), 0700);
    writeTime(static_cast<long>(std::time(nullptr)) - 7000, "broadcast");

    EventLoop loop(4, 32, 64);
    ChildRunnerOptions childOptions;
    childOptions.startupGap = std::chrono::milliseconds(0);
    childOptions.regularGap = std::chrono::milliseconds(0);
    childOptions.startupWindow = std::chrono::milliseconds(0);
    ChildProcessRunner children(childOptions);
    LogCapture capture;
    LunaClientOptions lunaOptions;
    lunaOptions.executable = script;
    LunaClient luna(loop, children, &capture.logger, lunaOptions);
    NtpClient client(loop, luna, &capture.logger);
    std::thread loopThread([&loop] { loop.run(); });

    Json config = Json::object();
    Json ntp = Json::object();
    ntp.set("server", Json::text("127.0.0.1"));
    ntp.set("port", Json::numeric(port));
    config.set("ntp", ntp);
    // A failed check is thrown after the threads are joined, which a live thread forbids.
    std::string failure;
    try {
        check(client.start(config), "configured native NTP client should start");
        // The printed offset grows with the seconds the test has run (+7001.092 was seen), so
        // only its sign and leading digits are checked.
        check(waitFor([&capture] { return capture.has("clock stayed +70"); }),
              "a clock that stays out is logged");
        check(capture.has("on its broadcast time"), "the log names the source the clock follows");
        check(!capture.has("ntp: set the clock"), "a clock that stayed out is not counted as set");

        // The clock now takes the time: the next sync sets it and logs the recovery.
        writeTime(static_cast<long>(std::time(nullptr)), "sdp");
        client.sync();
        check(waitFor([&capture] { return capture.has("ntp: set the clock from 127.0.0.1"); }),
              "a clock that takes the time is logged as set");
        check(capture.has("ntp: syncing with 127.0.0.1 again"), "the error is cleared");
    } catch (const std::exception &error) {
        failure = error.what();
    }

    client.stop();
    loop.stop();
    loopThread.join();
    stop = true;
    responder.join();
    close(server);
    unlink(script.c_str());
    unlink(timeFile.c_str());
    rmdir(created);
    if (!failure.empty())
        throw std::runtime_error(failure);
}
} // namespace

int main() {
    try {
        int server = -1;
        const uint16_t port = startNtpServer(server);
        std::thread responder([server] {
            uint8_t request[512]{};
            sockaddr_in client{};
            socklen_t clientLength = sizeof(client);
            const ssize_t count = recvfrom(server, request, sizeof(request), 0,
                                           reinterpret_cast<sockaddr *>(&client), &clientLength);
            if (count < 48)
                return;
            uint8_t reply[48]{};
            reply[0] = static_cast<uint8_t>((4 << 3) | 4);
            reply[1] = 2;
            std::memcpy(reply + 24, request + 40, 8);
            const uint32_t seconds = read32(request + 40, 0);
            const uint32_t fraction = read32(request + 40, 4);
            double unixMs = (static_cast<double>(seconds) - 2208988800.0) * 1000.0 +
                            static_cast<double>(fraction) / 4294967296.0 * 1000.0;
            unixMs += 40.0;
            writeTimestamp(reply, 32, unixMs);
            writeTimestamp(reply, 40, unixMs);
            (void)sendto(server, reply, sizeof(reply), 0,
                         reinterpret_cast<sockaddr *>(&client), clientLength);
        });

        EventLoop loop(4, 32, 64);
        ChildRunnerOptions childOptions;
        childOptions.startupGap = std::chrono::milliseconds(0);
        childOptions.regularGap = std::chrono::milliseconds(0);
        childOptions.startupWindow = std::chrono::milliseconds(0);
        ChildProcessRunner children(childOptions);
        LogCapture capture("debug");
        LunaClientOptions lunaOptions;
        lunaOptions.executable = CLEANTV_FAKE_LUNA_SEND;
        LunaClient luna(loop, children, &capture.logger, lunaOptions);
        NtpClient client(loop, luna, &capture.logger);

        Json config = Json::object();
        Json ntp = Json::object();
        ntp.set("server", Json::text("127.0.0.1"));
        ntp.set("port", Json::numeric(port));
        config.set("ntp", ntp);
        check(client.start(config), "configured native NTP client should start");

        std::thread loopThread([&loop] { loop.run(); });
        const bool set = waitFor(
            [&capture] { return capture.has("ntp: set the clock from 127.0.0.1 (stratum 2)"); });
        client.stop();
        loop.stop();
        loopThread.join();
        responder.join();
        close(server);
        check(set, "native client sets the clock through Luna");

        ntp.set("enabled", Json::flag(false));
        config.set("ntp", ntp);
        check(!client.start(config), "a disabled NTP client does not start");
        checkClockNotTaken();
        std::printf("native NTP client runtime check passed\n");
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
