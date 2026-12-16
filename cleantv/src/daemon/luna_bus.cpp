#include "daemon/luna_bus.hpp"
#include "daemon/logger.hpp"
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <unistd.h>

namespace cleantv {
namespace daemon {
namespace {
// lunaservice.h's LSError, with room to spare should a release add a field.
struct LSError {
    int error_code;
    char *message;
    const char *file;
    int line;
    const char *func;
    void *padding;
    unsigned long magic;
    char spare[64];
};
using LSFilterFunc = bool (*)(void *handle, void *message, void *context);
using GSourceFunc = int (*)(void *data);
} // namespace

struct LunaBus::Library {
    void *luna = nullptr;
    bool (*LSErrorInit)(LSError *) = nullptr;
    void (*LSErrorFree)(LSError *) = nullptr;
    bool (*LSRegister)(const char *, void **, LSError *) = nullptr;
    bool (*LSUnregister)(void *, LSError *) = nullptr;
    bool (*LSGmainAttach)(void *, void *, LSError *) = nullptr;
    bool (*LSCall)(void *, const char *, const char *, LSFilterFunc, void *, unsigned long *,
                   LSError *) = nullptr;
    bool (*LSCallOneReply)(void *, const char *, const char *, LSFilterFunc, void *,
                           unsigned long *, LSError *) = nullptr;
    bool (*LSCallCancel)(void *, unsigned long, LSError *) = nullptr;
    const char *(*LSMessageGetPayload)(void *) = nullptr;
    unsigned long (*LSMessageGetResponseToken)(void *) = nullptr;
    void *(*g_main_context_new)() = nullptr;
    void (*g_main_context_unref)(void *) = nullptr;
    void *(*g_main_loop_new)(void *, int) = nullptr;
    void (*g_main_loop_run)(void *) = nullptr;
    void (*g_main_loop_quit)(void *) = nullptr;
    void (*g_main_loop_unref)(void *) = nullptr;
    void *(*g_idle_source_new)() = nullptr;
    void (*g_source_set_callback)(void *, GSourceFunc, void *, void (*)(void *)) = nullptr;
    unsigned (*g_source_attach)(void *, void *) = nullptr;
    void (*g_source_unref)(void *) = nullptr;
    std::string missing;

    template <typename Function> void bind(void *library, Function &target, const char *name) {
        target = reinterpret_cast<Function>(dlsym(library, name));
        if (!target && missing.empty())
            missing = name;
    }

    // Empty on success, else what is missing.
    std::string load() {
        const char *lunaPath = std::getenv("CLEANTV_LUNA_LIBRARY");
        luna = dlopen(lunaPath && *lunaPath ? lunaPath : "libluna-service2.so.3",
                      RTLD_NOW | RTLD_LOCAL);
        if (!luna)
            return dlerror();
        // glib comes through the library's own dependencies, which dlsym on
        // its handle searches too.
        void *glib = luna;
        bind(luna, LSErrorInit, "LSErrorInit");
        bind(luna, LSErrorFree, "LSErrorFree");
        bind(luna, LSRegister, "LSRegister");
        bind(luna, LSUnregister, "LSUnregister");
        bind(luna, LSGmainAttach, "LSGmainAttach");
        bind(luna, LSCall, "LSCall");
        bind(luna, LSCallOneReply, "LSCallOneReply");
        bind(luna, LSCallCancel, "LSCallCancel");
        bind(luna, LSMessageGetPayload, "LSMessageGetPayload");
        bind(luna, LSMessageGetResponseToken, "LSMessageGetResponseToken");
        bind(glib, g_main_context_new, "g_main_context_new");
        bind(glib, g_main_context_unref, "g_main_context_unref");
        bind(glib, g_main_loop_new, "g_main_loop_new");
        bind(glib, g_main_loop_run, "g_main_loop_run");
        bind(glib, g_main_loop_quit, "g_main_loop_quit");
        bind(glib, g_main_loop_unref, "g_main_loop_unref");
        bind(glib, g_idle_source_new, "g_idle_source_new");
        bind(glib, g_source_set_callback, "g_source_set_callback");
        bind(glib, g_source_attach, "g_source_attach");
        bind(glib, g_source_unref, "g_source_unref");
        return missing.empty() ? std::string() : "no " + missing;
    }
};

namespace {
struct Task {
    std::function<void()> run;
};
int runTask(void *data) {
    static_cast<Task *>(data)->run();
    return 0;
}
void dropTask(void *data) { delete static_cast<Task *>(data); }

std::string errorText(const LSError &error) {
    return error.message ? error.message : "error " + std::to_string(error.error_code);
}
} // namespace

std::shared_ptr<LunaBus> LunaBus::start(Logger *logger) {
    std::shared_ptr<LunaBus> bus(new LunaBus(logger));
    bus->lib_.reset(new Library());
    const std::string failure = bus->lib_->load();
    if (!failure.empty()) {
        if (logger)
            logger->info("luna: staying on luna-send, the bus library is not usable (" +
                         failure + ")");
        return std::shared_ptr<LunaBus>();
    }
    bus->context_ = bus->lib_->g_main_context_new();
    bus->mainLoop_ = bus->lib_->g_main_loop_new(bus->context_, 0);
    LunaBus *raw = bus.get();
    bus->thread_ = std::thread([raw]() { raw->runBus(); });
    // Registering takes about 8 ms; waiting for it puts the subscriptions made
    // at start-up on the bus too.
    std::unique_lock<std::mutex> lock(bus->mutex_);
    bus->settledChanged_.wait_for(lock, std::chrono::seconds(2),
                                  [raw]() { return raw->settled_; });
    if (bus->settled_ && !bus->ready_)
        return std::shared_ptr<LunaBus>();
    return bus;
}

void LunaBus::settle() {
    std::lock_guard<std::mutex> lock(mutex_);
    settled_ = true;
    settledChanged_.notify_all();
}

LunaBus::LunaBus(Logger *logger) : logger_(logger) {}

LunaBus::~LunaBus() {
    if (thread_.joinable()) {
        // Queued rather than called: the loop may not be running yet, and a
        // quit before it starts would be lost.
        invoke([this]() { lib_->g_main_loop_quit(mainLoop_); });
        thread_.join();
    }
    if (mainLoop_)
        lib_->g_main_loop_unref(mainLoop_);
    if (context_)
        lib_->g_main_context_unref(context_);
}

void LunaBus::runBus() {
    LSError error;
    std::memset(&error, 0, sizeof error);
    lib_->LSErrorInit(&error);
    // Like luna-send's com.webos.lunasend-<pid>: the role allows the prefix.
    const std::string name =
        "io.github.leonardpitzu.cleantv.daemon-" + std::to_string(static_cast<long>(getpid()));
    if (!lib_->LSRegister(name.c_str(), &handle_, &error)) {
        if (logger_)
            logger_->info("luna: staying on luna-send, the hub did not let the daemon on (" +
                          errorText(error) + ")");
        lib_->LSErrorFree(&error);
        settle();
        return;
    }
    if (!lib_->LSGmainAttach(handle_, mainLoop_, &error)) {
        if (logger_)
            logger_->warning("luna: staying on luna-send, could not attach to the bus (" +
                             errorText(error) + ")");
        lib_->LSErrorFree(&error);
        lib_->LSUnregister(handle_, &error);
        handle_ = nullptr;
        settle();
        return;
    }
    if (logger_)
        logger_->info("luna: calls go over the bus as " + name);
    ready_ = true;
    settle();
    lib_->g_main_loop_run(mainLoop_);
    ready_ = false;
    lib_->LSErrorInit(&error);
    if (!lib_->LSUnregister(handle_, &error))
        lib_->LSErrorFree(&error);
    handle_ = nullptr;
    std::lock_guard<std::mutex> lock(mutex_);
    pending_.clear();
}

void LunaBus::invoke(std::function<void()> task) {
    void *source = lib_->g_idle_source_new();
    lib_->g_source_set_callback(source, runTask, new Task{std::move(task)}, dropTask);
    lib_->g_source_attach(source, context_);
    lib_->g_source_unref(source);
}

unsigned long LunaBus::call(const std::string &uri, const std::string &payload, bool subscribe,
                            ReplyHandler handler) {
    unsigned long id;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        id = ++nextId_;
        Pending &pending = pending_[id];
        pending.uri = uri.compare(0, 7, "luna://") == 0 ? uri : "luna://" + uri;
        pending.payload = payload;
        pending.subscribe = subscribe;
        pending.handler = std::move(handler);
    }
    invoke([this, id]() { send(id); });
    return id;
}

void LunaBus::cancel(unsigned long id) {
    {
        // Gone from the table at once, so no reply is handed on after this.
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = pending_.find(id);
        if (found == pending_.end())
            return;
        if (!found->second.token) {
            pending_.erase(found);
            return;
        }
        found->second.handler = ReplyHandler();
    }
    invoke([this, id]() { cancelOnBus(id); });
}

void LunaBus::send(unsigned long id) {
    std::string uri, payload;
    bool subscribe;
    ReplyHandler handler;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = pending_.find(id);
        if (found == pending_.end())
            return;
        uri = found->second.uri;
        payload = found->second.payload;
        subscribe = found->second.subscribe;
        handler = found->second.handler;
    }
    LSError error;
    std::memset(&error, 0, sizeof error);
    lib_->LSErrorInit(&error);
    unsigned long token = 0;
    const bool sent = subscribe
        ? lib_->LSCall(handle_, uri.c_str(), payload.c_str(), onReply, this, &token, &error)
        : lib_->LSCallOneReply(handle_, uri.c_str(), payload.c_str(), onReply, this, &token,
                               &error);
    if (!sent) {
        if (logger_)
            logger_->warning("luna: " + uri + " not sent over the bus (" + errorText(error) +
                             ")");
        lib_->LSErrorFree(&error);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pending_.erase(id);
        }
        if (handler)
            handler(false, std::string());
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = pending_.find(id);
        if (found != pending_.end()) {
            found->second.token = token;
            return;
        }
    }
    // Cancelled while it was being sent.
    lib_->LSErrorInit(&error);
    if (!lib_->LSCallCancel(handle_, token, &error))
        lib_->LSErrorFree(&error);
}

void LunaBus::cancelOnBus(unsigned long id) {
    unsigned long token = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto found = pending_.find(id);
        if (found == pending_.end())
            return;
        token = found->second.token;
        pending_.erase(found);
    }
    LSError error;
    std::memset(&error, 0, sizeof error);
    lib_->LSErrorInit(&error);
    if (token && !lib_->LSCallCancel(handle_, token, &error))
        lib_->LSErrorFree(&error);
}

void LunaBus::deliver(unsigned long token, const char *payload) {
    ReplyHandler handler;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = pending_.begin(); it != pending_.end(); ++it) {
            if (it->second.token != token)
                continue;
            handler = it->second.handler;
            if (!it->second.subscribe)
                pending_.erase(it);
            break;
        }
    }
    if (handler)
        handler(true, payload ? payload : "");
}

bool LunaBus::onReply(void *, void *message, void *context) {
    LunaBus *bus = static_cast<LunaBus *>(context);
    bus->deliver(bus->lib_->LSMessageGetResponseToken(message),
                 bus->lib_->LSMessageGetPayload(message));
    return true;
}
} // namespace daemon
} // namespace cleantv
