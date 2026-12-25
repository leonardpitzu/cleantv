#include "daemon/child_process.hpp"
#include "core/text.hpp"
#include "core/clock.hpp"
#include "daemon/adblock_manager.hpp"
#include "daemon/config.hpp"
#include "daemon/devtools_firewall.hpp"
#include "daemon/update_blocker.hpp"
#include "daemon/services_keeper.hpp"
#include "daemon/event_loop.hpp"
#include "daemon/heartbeat.hpp"
#include "daemon/http_frontdoor.hpp"
#include "daemon/tv_core.hpp"
#include "daemon/http_server.hpp"
#include "daemon/logger.hpp"
#include "daemon/luna.hpp"
#include "daemon/mqtt_bridge.hpp"
#include "daemon/paths.hpp"
#include "daemon/remote_battery.hpp"
#include "daemon/state_subscriptions.hpp"
#include "service/adblock_store.hpp"
#include "service/lg_settings.hpp"
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <sys/mount.h>
#include <unistd.h>

namespace {
using cleantv::Json;
using namespace cleantv::daemon;

volatile std::sig_atomic_t shutdownRequested = 0;

void requestShutdown(int) {
    shutdownRequested = 1;
}

bool installSignalHandlers() {
    struct sigaction action;
    action.sa_handler = requestShutdown;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    return sigaction(SIGTERM, &action, nullptr) == 0 && sigaction(SIGINT, &action, nullptr) == 0;
}

void usage(std::ostream &output) {
    output << "Usage: cleantv-daemon [--config PATH] [--heartbeat PATH] [--workers COUNT]\n"
           << "                         [--listen] [--assets-root PATH]\n"
           << "                         [--proc-root PATH] [--system-root PATH]\n"
           << "                         [--restore-adblock]\n"
           << "       cleantv-daemon --help\n";
}

size_t parseWorkers(const std::string &value) {
    char *end = nullptr;
    const unsigned long parsed = std::strtoul(value.c_str(), &end, 10);
    if (value.empty() || !end || *end || parsed < 1 || parsed > 64)
        throw std::runtime_error("--workers must be between 1 and 64");
    return static_cast<size_t>(parsed);
}

std::string configuredLogLevel(const cleantv::Json &document) {
    const cleantv::Json logging = document["logging"];
    const cleantv::Json level = logging["level"];
    return logging.isObject() && level.isString() ? level.string() : "info";
}

// Every module runs unless the environment switches it off with NAME=0, which
// the tests do to keep the Luna calls they record to the ones they ask for.
bool moduleEnabled(const char *name) {
    const char *value = std::getenv(name);
    return !value || std::string(value) != "0";
}

// What the resident daemon runs. Members are destroyed in reverse order: the HTTP
// server first, then the front door and the core, and the state subscriptions last.
struct Daemon {
    Daemon(EventLoop &loop, LunaClient &luna, ChildProcessRunner &children,
           CommandPolicyExecutor &commandPolicy, Logger &logger,
           const cleantv::daemon::ConfigLoadResult &loaded)
        : loop(loop), luna(luna), children(children), commandPolicy(commandPolicy),
          logger(logger), loaded(loaded), config(loaded.config.document) {}

    EventLoop &loop;
    LunaClient &luna;
    ChildProcessRunner &children;
    CommandPolicyExecutor &commandPolicy;
    Logger &logger;
    const cleantv::daemon::ConfigLoadResult &loaded;
    const Json config;
    std::string systemRoot;
    std::string procRoot;
    std::string assetsRoot;

    bool stateGroupsStarted = false;
    bool shutdownStarted = false;

    std::unique_ptr<StateSubscriptions> stateSubscriptions;
    std::unique_ptr<MqttBridge> mqtt;
    std::unique_ptr<RemoteBattery> remoteBattery;
    std::unique_ptr<AdBlockManager> adBlockManager;
    std::unique_ptr<DevtoolsFirewall> devtoolsFirewall;
    std::unique_ptr<ServicesKeeper> servicesKeeper;
    std::unique_ptr<UpdateBlocker> updateBlocker;
    std::unique_ptr<TvCore> core;
    std::unique_ptr<HttpFrontDoor> frontDoor;
    HttpServer httpServer;
};

void startStateGroups(Daemon &d) {
    if (d.stateGroupsStarted)
        return;
    d.stateGroupsStarted = true;
    if (!d.stateSubscriptions || !d.stateSubscriptions->start())
        return;
    if (d.remoteBattery && !d.remoteBattery->start())
        d.logger.warning("remote battery: could not start native poller");
}

// On the loop once it runs: with MQTT, the discovery reads first and the state
// groups after them; then the bridge.
void startStateAndMqtt(Daemon &d) {
    Daemon *daemon = &d;
    if (d.mqtt)
        d.mqtt->start([daemon]() { startStateGroups(*daemon); });
    else
        startStateGroups(d);
}

void watchStateChanges(Daemon &d) {
    Daemon *daemon = &d;
    d.stateSubscriptions->cache().onChange([daemon](const cleantv::state::Event &event) {
        Daemon &d = *daemon;
        if (d.core)
            d.core->expireStats(event.group);
        const bool systemOn = event.group == "power" && event.key == "systemOn" &&
                              event.value.isBoolean();
        // LG's own start-up switches some settings on again.
        if (systemOn && event.value.boolean())
            (void)d.loop.submitBlocking([daemon]() {
                if (daemon->core)
                    daemon->core->reapplyHeldSettings();
            });
        if (d.core && systemOn && event.value.boolean() && !event.snapshot)
            d.core->bluetoothSwitchedOn();
        if (d.core && event.group == "audio" && event.key == "output" && event.value.isString())
            d.core->soundOutputChanged(event.value.string());
        if (d.remoteBattery && systemOn)
            d.remoteBattery->setPowerOn(event.value.boolean());
        if (d.mqtt && systemOn)
            d.mqtt->setSystemOn(event.value.boolean());
    });
}

void createCore(Daemon &d) {
    d.core.reset(new TvCore(
        d.loaded.config, CLEANTV_SERVER_VERSION, dataDirectory(), d.loaded.path, d.luna,
        d.children, d.procRoot, d.systemRoot, &d.logger,
        &d.commandPolicy, d.stateSubscriptions.get(),
        d.adBlockManager.get(), &d.loop));
    d.frontDoor.reset(new HttpFrontDoor(*d.core, d.assetsRoot));
    if (d.mqtt)
        d.mqtt->attachCore(*d.core);
}

// Background services held off: bind the stubs of the services switched off,
// and stop one that came back.
void startServicesKeeper(Daemon &d) {
    Daemon *daemon = &d;
    const cleantv::service::BackgroundServiceRunner run =
        [daemon](const std::string &program, const std::vector<std::string> &arguments,
                 std::chrono::milliseconds timeout) {
            ChildOptions options;
            options.arguments.push_back(program);
            options.arguments.insert(options.arguments.end(), arguments.begin(), arguments.end());
            options.timeout = timeout;
            options.maximumOutputBytes = 16 * 1024;
            return daemon->children.run(options).succeeded();
        };
    ServicesKeeperDeps deps;
    deps.systemRoot = d.systemRoot;
    deps.dataRoot = dataDirectory();
    deps.procRoot = d.procRoot;
    deps.run = [run](const std::string &program, const std::vector<std::string> &arguments) {
        return run(program, arguments, std::chrono::milliseconds(12000));
    };
    deps.bindStubs = [daemon, run](const cleantv::service::BackgroundServiceInfo &info,
                                   const std::string &) {
        cleantv::service::BackgroundServiceRoots roots;
        roots.systemRoot = daemon->systemRoot;
        roots.dataRoot = dataDirectory();
        roots.procRoot = daemon->procRoot;
        std::string error;
        return cleantv::service::setBackgroundServiceStubs(info, true, roots, run, error);
    };
    deps.terminate = [](int pid) { (void)kill(pid, SIGTERM); };
    deps.later = [daemon](std::chrono::milliseconds delay, std::function<void()> task) {
        (void)daemon->loop.scheduleAfter(delay, std::move(task));
    };
    deps.log = [daemon](const std::string &message) { daemon->logger.info(message); };
    d.servicesKeeper.reset(new ServicesKeeper(std::move(deps)));
    (void)d.loop.submitBlocking([daemon]() { (void)daemon->servicesKeeper->start(); });
    const auto enforce = [daemon]() {
        (void)daemon->loop.submitBlocking(
            [daemon]() { (void)daemon->servicesKeeper->enforce(); });
    };
    (void)d.loop.scheduleAfter(std::chrono::milliseconds(30000), enforce);
    (void)d.loop.scheduleEvery(std::chrono::minutes(5), enforce);
}

// FW Block's layers against firmware updates: the full check at start and every
// 10 minutes, the look for a download every 30 s.
void startUpdateBlocker(Daemon &d) {
    Daemon *daemon = &d;
    UpdateBlockerDeps deps;
    deps.systemRoot = d.systemRoot;
    deps.dataRoot = dataDirectory();
    deps.luna = [daemon](const std::string &uri, const Json &payload) {
        LunaReply reply;
        return callAndWait(daemon->luna, uri, payload, reply, std::chrono::seconds(8),
                           std::chrono::milliseconds(5000))
            ? reply.response : Json();
    };
    deps.run = [daemon](const std::vector<std::string> &arguments, std::string *output) {
        ChildOptions options;
        options.arguments = arguments;
        options.timeout = std::chrono::milliseconds(8000);
        options.maximumOutputBytes = 16 * 1024;
        const ChildResult result = daemon->children.run(options);
        if (output) *output = result.standardOutput;
        return result.error.empty() && !result.timedOut ? result.exitCode : -1;
    };
    deps.blockHosts = [daemon](bool blocked) {
        return daemon->adBlockManager &&
               daemon->adBlockManager->setTvUpdatesBlocked(blocked)["ok"].boolean(false);
    };
    deps.bindMount = [](const std::string &source, const std::string &target) {
        return ::mount(source.c_str(), target.c_str(), nullptr, MS_BIND, nullptr) == 0;
    };
    deps.unmount = [](const std::string &target) { return ::umount2(target.c_str(), 0) == 0; };
    deps.now = []() { return static_cast<int64_t>(std::time(nullptr)); };
    deps.log = [daemon](const std::string &message) { daemon->logger.info(message); };
    d.updateBlocker.reset(new UpdateBlocker(std::move(deps)));
    d.core->setUpdateBlocker(d.updateBlocker.get());
    const auto check = [daemon]() {
        (void)daemon->loop.submitBlocking([daemon]() { (void)daemon->updateBlocker->check(); });
    };
    check();
    (void)d.loop.scheduleEvery(std::chrono::minutes(10), check);
    (void)d.loop.scheduleEvery(std::chrono::seconds(30), [daemon]() {
        (void)daemon->loop.submitBlocking([daemon]() { daemon->updateBlocker->guard(); });
    });
}

// Builds and starts everything the --listen daemon runs, before the loop runs.
void startModules(Daemon &d, bool mqttEnabled, bool stateEnabled) {
    d.devtoolsFirewall.reset(new DevtoolsFirewall(d.children, d.systemRoot, d.procRoot,
                                                  &d.logger));
    d.adBlockManager.reset(new AdBlockManager(d.loop, d.luna, dataDirectory(), runtimeDirectory(),
                                              d.systemRoot, &d.logger));
    std::string adBlockError;
    if (!d.adBlockManager->start(&adBlockError))
        throw std::runtime_error("could not start the ad blocker" +
                                 (adBlockError.empty() ? std::string() : ": " + adBlockError));
    d.stateSubscriptions.reset(new StateSubscriptions(
        d.loop, d.luna, cleantv::state::MappingOptions(), &d.logger));
    if (mqttEnabled)
        d.mqtt.reset(new MqttBridge(d.loop, d.luna, d.stateSubscriptions->cache(), d.config,
                                    d.systemRoot, d.logger));
    d.remoteBattery.reset(new RemoteBattery(d.loop, d.luna, runtimeDirectory(), d.systemRoot,
                                            &d.logger));
    watchStateChanges(d);
    createCore(d);

    std::string serverError;
    HttpServerOptions httpOptions;
    httpOptions.port = static_cast<unsigned short>(d.loaded.config.port);
    httpOptions.workerCount = 32;
    Daemon *daemon = &d;
    if (!d.httpServer.start(
            httpOptions, [daemon](HttpExchange &exchange) { daemon->frontDoor->handle(exchange); },
            serverError))
        throw std::runtime_error("could not start HTTP front door: " + serverError);

    // Settings LG's own start-up switches back on are written off again.
    (void)d.loop.submitBlocking([daemon]() { daemon->core->runStartupTasks(); });
    if (moduleEnabled("CLEANTV_SERVICES"))
        startServicesKeeper(d);
    // Developer Mode opens WebAppMgr's DevTools on port 9998 to the whole
    // network; the rule that closes it is lost at every reboot.
    const bool debuggerAllowed = d.config["allowNetworkDebugger"].isBoolean() &&
                                 d.config["allowNetworkDebugger"].boolean();
    (void)d.loop.submitBlocking([daemon, debuggerAllowed]() {
        (void)daemon->devtoolsFirewall->setNetworkAllowed(debuggerAllowed);
    });
    if (moduleEnabled("CLEANTV_UPDATE_BLOCK"))
        startUpdateBlocker(d);
    if (stateEnabled && !d.loop.post([daemon]() { startStateAndMqtt(*daemon); }))
        throw std::runtime_error("could not schedule native state subscriptions");
}

// Called every 250 ms once a shutdown is asked for: stops taking MQTT commands,
// and once the one running has finished, what holds Luna children, then the loop.
void shutdownStep(Daemon &d) {
    if (!d.shutdownStarted) {
        d.shutdownStarted = true;
        if (d.mqtt)
            d.mqtt->stopTakingCommands();
    }
    if (d.mqtt && !d.mqtt->idle())
        return;
    // Luna children are cancelled on the loop thread; its worker pool drains
    // them as the loop stops.
    if (d.remoteBattery)
        d.remoteBattery->stop();
    if (d.adBlockManager)
        d.adBlockManager->stop();
    if (d.mqtt)
        d.mqtt->stopPublishing();
    if (d.stateSubscriptions)
        d.stateSubscriptions->stop();
    d.loop.stop();
}

// After the loop has stopped: the threads that run outside it.
void stopThreads(Daemon &d) {
    if (d.mqtt)
        d.mqtt->stop();
    d.httpServer.stop();
}
} // namespace

int main(int argc, char **argv) {
    using namespace cleantv;
    using namespace cleantv::daemon;
    const auto processStartedAt = std::chrono::steady_clock::now();
    // Milliseconds since main() began, for the start-up milestones in the log.
    auto sinceStart = [processStartedAt]() {
        return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::steady_clock::now() - processStartedAt)
                                  .count()) +
               " ms";
    };

    try {
        ConfigLoadOptions configOptions;
        std::string heartbeatPath = "/var/run/cleantv.beat";
        std::string assetsRoot = "/var/lib/cleantv/assets";
        std::string procRoot = "/proc";
        std::string systemRoot = "/";
        size_t workerCount = 8;
        bool listen = false;
        bool restoreAdBlock = false;
        for (int index = 1; index < argc; ++index) {
            const std::string argument = argv[index];
            if (argument == "--help" || argument == "-h") {
                usage(std::cout);
                return 0;
            }
            if ((argument == "--config" || argument == "--heartbeat" || argument == "--workers" ||
                 argument == "--assets-root" ||
                 argument == "--proc-root" || argument == "--system-root") &&
                index + 1 >= argc)
                throw std::runtime_error(argument + " requires a value");
            if (argument == "--config")
                configOptions.overridePath = argv[++index];
            else if (argument == "--heartbeat")
                heartbeatPath = argv[++index];
            else if (argument == "--workers")
                workerCount = parseWorkers(argv[++index]);
            else if (argument == "--assets-root")
                assetsRoot = argv[++index];
            else if (argument == "--proc-root")
                procRoot = argv[++index];
            else if (argument == "--system-root")
                systemRoot = argv[++index];
            else if (argument == "--listen")
                listen = true;
            else if (argument == "--restore-adblock")
                restoreAdBlock = true;
            else
                throw std::runtime_error("unknown argument: " + argument);
        }

        if (restoreAdBlock) {
            if (listen)
                throw std::runtime_error(
                    "--restore-adblock cannot be combined with another operation");
            service::AdBlockStore adBlock(dataDirectory(), runtimeDirectory(), systemRoot);
            std::string error;
            if (!adBlock.restoreAtBoot(true, &error))
                throw std::runtime_error("could not restore ad-block hosts table" +
                                         (error.empty() ? std::string() : ": " + error));
            return 0;
        }
        const ConfigLoadResult loaded = ConfigLoader::load(configOptions);
        const char *supervisedValue = std::getenv("CLEANTV_SUPERVISED");
        const bool supervised = supervisedValue && std::string(supervisedValue) == "1";
        const pid_t supervisorPid = getppid();
        LoggerOptions loggerOptions;
        loggerOptions.configLevel = configuredLogLevel(loaded.config.document);
        Logger logger(std::move(loggerOptions));
        for (const std::string &warning : loaded.warnings)
            logger.warning(warning);

        const bool stateEnabled = moduleEnabled("CLEANTV_STATE");
        const bool mqttRequested = moduleEnabled("CLEANTV_MQTT");
        // MQTT publishes the live state, so it needs the state subscriptions.
        const bool mqttEnabled = mqttRequested && stateEnabled &&
            mqttConfigured(loaded.config.document);
        // Only MQTT switched on without a broker is worth a warning.
        if (listen && mqttRequested && stateEnabled && !mqttEnabled &&
            loaded.config.document["mqtt"]["enabled"].boolean())
            logger.warning("MQTT requires an enabled broker with a host");

        // Each live Luna subscription holds a worker for as long as it runs: eight
        // of them with the state groups on, and a one-shot call queued behind a
        // full set waits for a subscription to end, which it never does.
        const size_t stateWorkerFloor = 12;
        if (stateEnabled && workerCount < stateWorkerFloor) {
            logger.info("native state raises the blocking workers to " +
                        std::to_string(stateWorkerFloor) + " for its Luna subscriptions");
            workerCount = stateWorkerFloor;
        }

        if (!installSignalHandlers())
            throw std::runtime_error("could not install SIGTERM/SIGINT handlers");

        EventLoop loop(workerCount, 64, 256, [&logger](std::exception_ptr error) {
            try {
                if (error)
                    std::rethrow_exception(error);
            } catch (const std::exception &exception) {
                logger.error(std::string("event loop callback failed: ") + exception.what());
            } catch (...) {
                logger.error("event loop callback failed with an unknown exception");
            }
        });
        ChildProcessRunner children;
        LunaClient luna(loop, children, &logger);
        // A stand-in luna-send (the tests) keeps every call on luna-send.
        const char *lunaSend = std::getenv("CLEANTV_LUNA_SEND");
        if (moduleEnabled("CLEANTV_LUNA_BUS") && !(lunaSend && *lunaSend))
            luna.useBus(LunaBus::start(&logger));
        CommandPolicyExecutor commandPolicy(luna, &logger);
        Heartbeat heartbeat(loop, heartbeatPath);
        Daemon daemon(loop, luna, children, commandPolicy, logger, loaded);
        daemon.systemRoot = systemRoot;
        daemon.procRoot = procRoot;
        daemon.assetsRoot = assetsRoot;
        if (listen) {
            startModules(daemon, mqttEnabled, stateEnabled);
            logger.info("startup: HTTP front door listening " + sinceStart() + " after main()");
        }

        const EventLoop::TimerId signalPoll = loop.scheduleEvery(
            EventLoop::Milliseconds(250), [&daemon, supervised, supervisorPid]() {
                if (shutdownRequested || (supervised && getppid() != supervisorPid))
                    shutdownStep(daemon);
            });
        if (!signalPoll || !heartbeat.start())
            throw std::runtime_error("could not initialize daemon timers");

        logger.info(std::string("starting resident runtime; config=") + loaded.path +
                    ", port=" + std::to_string(loaded.config.port) +
                    ", workers=" + std::to_string(workerCount) +
                    (listen ? ", HTTP front door=active" : ", HTTP front door=disabled") +
                    (supervised ? ", parent supervision=active" : "") +
                    ", HTTP engine=CivetWeb/" + HttpServer::libraryVersion());
        logger.info("startup: event loop running " + sinceStart() + " after main()");
        loop.run();
        stopThreads(daemon);
        heartbeat.stop();
        if (heartbeat.failed()) {
            logger.error("heartbeat write failed; stopping daemon");
            return 1;
        }
        logger.info("resident runtime stopped");
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "cleanTV daemon: %s\n", error.what());
        return 2;
    }
}
