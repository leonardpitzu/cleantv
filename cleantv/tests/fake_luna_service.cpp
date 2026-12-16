// Stands in for the TV's libluna-service2, and for the few glib calls the
// daemon reaches through it, so LunaBus can be tested on the host.
//   luna://test/echo      one reply: {"returnValue":true,"bus":true,"echo":<payload>}
//   luna://test/silent    never replies
//   luna://test/refuse    the call is refused, as for a service the role may not reach
//   luna://test/ticks     a subscription: three replies {"tick":1..3}
// CLEANTV_FAKE_LUNA_BUS_REFUSE=1 makes registration fail, like the hub without a role.
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>

namespace {
struct LSError {
    int error_code;
    char *message;
    const char *file;
    int line;
    const char *func;
    void *padding;
    unsigned long magic;
};
using LSFilterFunc = bool (*)(void *, void *, void *);
using GSourceFunc = int (*)(void *);
using GDestroyNotify = void (*)(void *);

struct Context {
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<std::function<void()>> tasks;
};
struct Loop {
    Context *context;
    bool quit = false;
};
struct Source {
    GSourceFunc callback = nullptr;
    void *data = nullptr;
    GDestroyNotify destroy = nullptr;
};
struct Handle {
    Context *context = nullptr;
};
struct Message {
    unsigned long token;
    std::string payload;
};

std::mutex stateMutex;
unsigned long nextToken = 0;
std::set<unsigned long> cancelledTokens;
int cancelCount = 0;
int callCount = 0;

void post(Context *context, std::function<void()> task) {
    std::lock_guard<std::mutex> lock(context->mutex);
    context->tasks.push_back(std::move(task));
    context->changed.notify_all();
}

void reply(Handle *handle, LSFilterFunc callback, void *data, unsigned long token,
           const std::string &payload) {
    post(handle->context, [handle, callback, data, token, payload]() {
        {
            std::lock_guard<std::mutex> lock(stateMutex);
            if (cancelledTokens.count(token))
                return;
        }
        Message message{token, payload};
        callback(handle, &message, data);
    });
}

bool fail(LSError *error, const char *text) {
    if (error) {
        error->error_code = -1;
        error->message = strdup(text);
    }
    return false;
}

bool startCall(void *rawHandle, const char *uri, const char *payload, LSFilterFunc callback,
               void *data, unsigned long *token, LSError *error, bool subscribe) {
    Handle *handle = static_cast<Handle *>(rawHandle);
    const std::string target = uri;
    if (target == "luna://test/refuse")
        return fail(error, "Not permitted");
    unsigned long issued;
    {
        std::lock_guard<std::mutex> lock(stateMutex);
        issued = ++nextToken;
        ++callCount;
    }
    *token = issued;
    if (target == "luna://test/echo")
        reply(handle, callback, data, issued,
              std::string("{\"returnValue\":true,\"bus\":true,\"echo\":") + payload + "}");
    else if (target == "luna://test/ticks" && subscribe)
        for (int tick = 1; tick <= 3; ++tick)
            reply(handle, callback, data, issued,
                  "{\"returnValue\":true,\"tick\":" + std::to_string(tick) + "}");
    return true;
}
} // namespace

extern "C" {
bool LSErrorInit(LSError *error) {
    std::memset(error, 0, sizeof *error);
    return true;
}
void LSErrorFree(LSError *error) {
    std::free(error->message);
    error->message = nullptr;
}
bool LSRegister(const char *, void **handle, LSError *error) {
    const char *refuse = std::getenv("CLEANTV_FAKE_LUNA_BUS_REFUSE");
    if (refuse && std::string(refuse) == "1")
        return fail(error, "Invalid permissions");
    *handle = new Handle();
    return true;
}
bool LSUnregister(void *handle, LSError *) {
    delete static_cast<Handle *>(handle);
    return true;
}
bool LSGmainAttach(void *handle, void *loop, LSError *) {
    static_cast<Handle *>(handle)->context = static_cast<Loop *>(loop)->context;
    return true;
}
bool LSCall(void *handle, const char *uri, const char *payload, LSFilterFunc callback,
            void *data, unsigned long *token, LSError *error) {
    return startCall(handle, uri, payload, callback, data, token, error, true);
}
bool LSCallOneReply(void *handle, const char *uri, const char *payload, LSFilterFunc callback,
                    void *data, unsigned long *token, LSError *error) {
    return startCall(handle, uri, payload, callback, data, token, error, false);
}
bool LSCallCancel(void *, unsigned long token, LSError *) {
    std::lock_guard<std::mutex> lock(stateMutex);
    cancelledTokens.insert(token);
    ++cancelCount;
    return true;
}
const char *LSMessageGetPayload(void *message) {
    return static_cast<Message *>(message)->payload.c_str();
}
unsigned long LSMessageGetResponseToken(void *message) {
    return static_cast<Message *>(message)->token;
}

// For the test to read back.
int fakeLunaCancelCount() {
    std::lock_guard<std::mutex> lock(stateMutex);
    return cancelCount;
}
int fakeLunaCallCount() {
    std::lock_guard<std::mutex> lock(stateMutex);
    return callCount;
}

void *g_main_context_new() { return new Context(); }
void g_main_context_unref(void *context) {
    Context *owned = static_cast<Context *>(context);
    owned->tasks.clear(); // runs the destroy notifiers of sources never dispatched
    delete owned;
}
void *g_main_loop_new(void *context, int) { return new Loop{static_cast<Context *>(context)}; }
void g_main_loop_run(void *rawLoop) {
    Loop *loop = static_cast<Loop *>(rawLoop);
    Context *context = loop->context;
    std::unique_lock<std::mutex> lock(context->mutex);
    while (!loop->quit) {
        if (context->tasks.empty()) {
            context->changed.wait(lock);
            continue;
        }
        std::function<void()> task = std::move(context->tasks.front());
        context->tasks.pop_front();
        lock.unlock();
        task();
        task = nullptr;
        lock.lock();
    }
}
void g_main_loop_quit(void *rawLoop) {
    Loop *loop = static_cast<Loop *>(rawLoop);
    std::lock_guard<std::mutex> lock(loop->context->mutex);
    loop->quit = true;
    loop->context->changed.notify_all();
}
void g_main_loop_unref(void *loop) { delete static_cast<Loop *>(loop); }
void *g_idle_source_new() { return new Source(); }
void g_source_set_callback(void *rawSource, GSourceFunc callback, void *data,
                           GDestroyNotify destroy) {
    Source *source = static_cast<Source *>(rawSource);
    source->callback = callback;
    source->data = data;
    source->destroy = destroy;
}
unsigned g_source_attach(void *rawSource, void *context) {
    Source copy = *static_cast<Source *>(rawSource);
    // Idle sources here run once; the destroy notifier runs with the task.
    struct Once {
        Source source;
        ~Once() {
            if (source.destroy)
                source.destroy(source.data);
        }
    };
    std::shared_ptr<Once> once = std::make_shared<Once>();
    once->source = copy;
    post(static_cast<Context *>(context), [once]() {
        if (once->source.callback)
            once->source.callback(once->source.data);
    });
    return 1;
}
void g_source_unref(void *source) { delete static_cast<Source *>(source); }
}
