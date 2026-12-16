#include "daemon/luna.hpp"
#include "daemon/luna_bus.hpp"
#include <condition_variable>
#include <cstdlib>
#include <dlfcn.h>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace cleantv;
using namespace cleantv::daemon;

namespace {
void check(bool condition, const std::string &message) {
    if (!condition)
        throw std::runtime_error(message);
}

int fakeCount(const char *name) {
    void *library = dlopen(CLEANTV_FAKE_LUNA_SERVICE, RTLD_NOW | RTLD_LOCAL);
    check(library != nullptr, "could not open the stand-in library");
    int (*count)() = reinterpret_cast<int (*)()>(dlsym(library, name));
    check(count != nullptr, std::string("stand-in library has no ") + name);
    const int value = count();
    dlclose(library);
    return value;
}

ChildRunnerOptions fastStarts() {
    ChildRunnerOptions options;
    options.startupGap = std::chrono::milliseconds(0);
    options.regularGap = std::chrono::milliseconds(0);
    options.startupWindow = std::chrono::milliseconds(0);
    return options;
}

struct Harness {
    EventLoop loop{3, 16, 32};
    ChildProcessRunner children{fastStarts()};
    LunaClient luna;
    std::thread thread;

    explicit Harness(std::shared_ptr<LunaBus> bus)
        : luna(loop, children, nullptr, options()) {
        luna.useBus(std::move(bus));
        thread = std::thread([this]() { loop.run(); });
    }
    ~Harness() {
        loop.stop();
        thread.join();
    }
    static LunaClientOptions options() {
        LunaClientOptions options;
        options.executable = CLEANTV_FAKE_LUNA_SEND;
        return options;
    }

    LunaReply call(const std::string &uri, const std::string &appId = "",
                   std::chrono::milliseconds timeout = std::chrono::milliseconds(0)) {
        std::mutex mutex;
        std::condition_variable done;
        bool finished = false;
        LunaReply result;
        Json payload = Json::object();
        payload.set("ask", Json::text("x"));
        check(luna.call(uri, payload,
                        [&](const LunaReply &reply) {
                            std::lock_guard<std::mutex> lock(mutex);
                            result = reply;
                            finished = true;
                            done.notify_all();
                        },
                        appId, false, timeout),
              "call not accepted");
        std::unique_lock<std::mutex> lock(mutex);
        check(done.wait_for(lock, std::chrono::seconds(5), [&]() { return finished; }),
              "no reply to " + uri);
        return result;
    }
};

void testMissingLibrary() {
    setenv("CLEANTV_LUNA_LIBRARY", "/nonexistent/libluna-service2.so.3", 1);
    check(!LunaBus::start(nullptr), "a missing library should leave the daemon on luna-send");
    setenv("CLEANTV_LUNA_LIBRARY", CLEANTV_FAKE_LUNA_SERVICE, 1);
}

void testRefusedRegistration() {
    setenv("CLEANTV_FAKE_LUNA_BUS_REFUSE", "1", 1);
    check(!LunaBus::start(nullptr), "a hub that refuses the daemon should leave it on luna-send");
    unsetenv("CLEANTV_FAKE_LUNA_BUS_REFUSE");
}

void testCalls() {
    std::shared_ptr<LunaBus> bus = LunaBus::start(nullptr);
    check(bus && bus->ready(), "the bus should be ready once start returns");
    Harness harness(bus);

    LunaReply reply = harness.call("test/echo");
    check(reply.error.empty() && !reply.timedOut, "echo over the bus failed: " + reply.error);
    check(reply.response["bus"].boolean(), "echo should have gone over the bus");
    check(reply.response["echo"]["ask"].string() == "x", "the payload should reach the service");

    // A call the bus refuses goes to luna-send.
    reply = harness.call("test/refuse");
    check(reply.error.empty() && reply.response["returnValue"].boolean() &&
              !reply.response["bus"].boolean(),
          "a refused call should fall back to luna-send");

    // A call with an app id always goes to luna-send.
    const int callsBefore = fakeCount("fakeLunaCallCount");
    reply = harness.call("test/echo", "com.example.app");
    check(!reply.response["bus"].boolean(), "a call with an app id should use luna-send");
    check(fakeCount("fakeLunaCallCount") == callsBefore, "the bus should not see that call");

    const int cancelsBefore = fakeCount("fakeLunaCancelCount");
    reply = harness.call("test/silent", "", std::chrono::milliseconds(150));
    check(reply.timedOut && reply.error == "Luna call timed out",
          "a call the service never answers should time out");
    for (int i = 0; i < 50 && fakeCount("fakeLunaCancelCount") == cancelsBefore; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    check(fakeCount("fakeLunaCancelCount") == cancelsBefore + 1,
          "a timed-out call should be cancelled on the bus");
}

void testSubscription() {
    std::shared_ptr<LunaBus> bus = LunaBus::start(nullptr);
    check(bus && bus->ready(), "the bus should be ready");
    Harness harness(bus);
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<double> ticks;
    LunaSubscriptionHandlers handlers;
    handlers.message = [&](const Json &message) {
        std::lock_guard<std::mutex> lock(mutex);
        ticks.push_back(message["tick"].number());
        changed.notify_all();
    };
    std::shared_ptr<LunaSubscription> subscription =
        harness.luna.subscribe("test/ticks", Json::object(), "", handlers);
    check(subscription && subscription->start(), "subscription did not start");
    {
        std::unique_lock<std::mutex> lock(mutex);
        check(changed.wait_for(lock, std::chrono::seconds(5),
                               [&]() { return ticks.size() == 3; }),
              "the subscription should hand on every reply");
    }
    check(ticks[0] == 1 && ticks[2] == 3, "replies should arrive in order");
    const int cancelsBefore = fakeCount("fakeLunaCancelCount");
    subscription->stop();
    for (int i = 0; i < 50 && fakeCount("fakeLunaCancelCount") == cancelsBefore; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    check(fakeCount("fakeLunaCancelCount") == cancelsBefore + 1,
          "stopping should cancel the subscription on the bus");
}
} // namespace

int main() {
    setenv("CLEANTV_LUNA_LIBRARY", CLEANTV_FAKE_LUNA_SERVICE, 1);
    testMissingLibrary();
    testRefusedRegistration();
    testCalls();
    testSubscription();
    return 0;
}
