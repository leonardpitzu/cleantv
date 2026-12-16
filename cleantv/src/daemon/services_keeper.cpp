#include "daemon/services_keeper.hpp"

namespace cleantv {
namespace daemon {
ServicesKeeper::ServicesKeeper(ServicesKeeperDeps deps) : deps_(std::move(deps)) {}

bool ServicesKeeper::infoFor(const std::string &id, service::BackgroundServiceInfo &info) const {
    return service::backgroundServiceInfo(id, deps_.systemRoot, info) ||
           service::backgroundHiddenServiceDefinition(id, info);
}

std::vector<std::string> ServicesKeeper::start() {
    std::vector<std::string> list;
    std::string error;
    if (!service::readDisabledBackgroundServices(deps_.dataRoot, list, &error)) {
        if (deps_.log) deps_.log("services: " + error);
        return {};
    }
    if (!service::syncBackgroundServiceBootScript(deps_.systemRoot, deps_.dataRoot, list, &error) &&
        deps_.log)
        deps_.log("services: could not write the boot hook: " + error);

    if (service::backgroundSystemctlExecutable(deps_.systemRoot).empty()) return list;
    // The boot hook binds the stubs; this covers a TV the hook has not run on yet.
    for (const std::string &id : list) {
        service::BackgroundServiceInfo info;
        if (infoFor(id, info) && deps_.bindStubs) (void)deps_.bindStubs(info, id);
    }
    return list;
}

size_t ServicesKeeper::enforce() {
    std::vector<std::string> list;
    if (!service::readDisabledBackgroundServices(deps_.dataRoot, list) || list.empty()) return 0;
    const std::string systemctl = service::backgroundSystemctlExecutable(deps_.systemRoot);
    const std::string initctl = service::backgroundInitctlExecutable(deps_.systemRoot);
    size_t found = 0;
    for (const std::string &id : list) {
        service::BackgroundServiceInfo info;
        if (!infoFor(id, info) || info.bin.empty() ||
            service::backgroundServiceProcessIds(id, deps_.procRoot).empty())
            continue;
        ++found;
        if (deps_.log) deps_.log("services: " + id + " was running while switched off, stopping it");
        // The unit or job first, so nothing supervising it starts it again.
        if (deps_.run && !systemctl.empty() && !info.unit.empty()) (void)deps_.run(systemctl, {"stop", info.unit});
        if (deps_.run && !initctl.empty() && !info.upstart.empty()) (void)deps_.run(initctl, {"stop", info.upstart});
        // What the hub launched outside the unit is then signalled directly.
        if (deps_.later && deps_.terminate) {
            const std::string procRoot = deps_.procRoot;
            const auto terminate = deps_.terminate;
            deps_.later(std::chrono::milliseconds(3000), [id, procRoot, terminate]() {
                for (const int pid : service::backgroundServiceProcessIds(id, procRoot)) terminate(pid);
            });
        }
    }
    return found;
}

} // namespace daemon
} // namespace cleantv
