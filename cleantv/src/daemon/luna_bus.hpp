#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace cleantv {
namespace daemon {
class Logger;

// Luna calls over the daemon's own connection to the bus, through the TV's
// libluna-service2 loaded at run time, rather than a luna-send per call. On a
// G3 (webOS 11.2) a call costs about 0.2 ms of CPU this way and 8 ms through
// luna-send. The hub lets the daemon on only with a role naming its executable,
// which cleantvctl installs; without one, or without the library, the daemon
// stays on luna-send.
class LunaBus {
  public:
    // Called on the bus thread: sent is false where the call could not be made.
    using ReplyHandler = std::function<void(bool sent, const std::string &payload)>;

    // Connects on a thread of its own. Null where the library is missing or the
    // hub turns the daemon away; calls go to luna-send until ready().
    static std::shared_ptr<LunaBus> start(Logger *logger);
    ~LunaBus();
    LunaBus(const LunaBus &) = delete;
    LunaBus &operator=(const LunaBus &) = delete;

    bool ready() const { return ready_.load(); }
    // Any thread. A subscription's handler is called for each reply until
    // cancel(); a call's once. Returns the call's id.
    unsigned long call(const std::string &uri, const std::string &payload, bool subscribe,
                       ReplyHandler handler);
    void cancel(unsigned long id);

  private:
    struct Library;
    struct Pending {
        std::string uri;
        std::string payload;
        bool subscribe = false;
        ReplyHandler handler;
        unsigned long token = 0;
    };

    explicit LunaBus(Logger *logger);
    void runBus();
    void send(unsigned long id);
    void cancelOnBus(unsigned long id);
    void deliver(unsigned long token, const char *payload);
    static bool onReply(void *handle, void *message, void *context);
    void invoke(std::function<void()> task);
    void settle();

    Logger *logger_;
    std::unique_ptr<Library> lib_;
    void *context_ = nullptr;
    void *mainLoop_ = nullptr;
    void *handle_ = nullptr;
    std::atomic<bool> ready_{false};
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable settledChanged_;
    bool settled_ = false;
    std::map<unsigned long, Pending> pending_;
    unsigned long nextId_ = 0;
};
} // namespace daemon
} // namespace cleantv
