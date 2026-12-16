#pragma once

#include "core/json.hpp"
#include <chrono>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace cleantv {
namespace service {

struct BackgroundServiceProbe {
    std::string id;
    std::string unit;
    std::string upstart;
};

struct BackgroundServiceInfo {
    std::string id;
    std::string bin;
    std::string exe;
    std::string unit;
    std::string upstart;
    std::string jail;
};

bool backgroundServicesSupported(const std::string &systemRoot);
std::string backgroundSystemctlExecutable(const std::string &systemRoot);
std::string backgroundInitctlExecutable(const std::string &systemRoot);
std::vector<BackgroundServiceProbe> backgroundServiceProbes(
    const std::string &systemRoot);
bool backgroundServiceInfo(const std::string &id, const std::string &systemRoot,
                           BackgroundServiceInfo &info);
bool backgroundHiddenServiceDefinition(const std::string &id,
                                      BackgroundServiceInfo &info);
std::vector<std::string> backgroundServicePrograms(
    const std::string &id, const std::string &systemRoot);
std::vector<int> backgroundServiceProcessIds(const std::string &id,
                                             const std::string &procRoot);
std::string backgroundServiceStubPath(const std::string &dataRoot, bool javascript);
bool backgroundServiceStubbed(const std::string &procRoot, const std::string &path);
bool readDisabledBackgroundServices(const std::string &dataRoot,
                                    std::vector<std::string> &disabled,
                                    std::string *error = nullptr);
bool setBackgroundServiceDisabled(const std::string &dataRoot, const std::string &id,
                                  bool disabled,
                                  std::vector<std::string> &disabledServices,
                                  std::string *error = nullptr);
bool syncBackgroundServiceBootScript(const std::string &systemRoot,
                                    const std::string &dataRoot,
                                    const std::vector<std::string> &disabledServices,
                                    std::string *error = nullptr);
Json backgroundServicesStatus(const std::string &systemRoot,
                              const std::string &procRoot,
                              const std::string &dataRoot,
                              const std::map<std::string, bool> &managerRunning);

struct BackgroundServiceRoots {
    std::string systemRoot = "/";
    std::string dataRoot;
    std::string procRoot = "/proc";
};
// Runs a program to its end within the timeout; true when it exited 0.
using BackgroundServiceRunner = std::function<bool(
    const std::string &program, const std::vector<std::string> &arguments,
    std::chrono::milliseconds timeout)>;

// Binds the stub over a switched-off service's programs, and its jail's copy
// where it has one, or removes it.
bool setBackgroundServiceStubs(const BackgroundServiceInfo &info, bool stubbed,
                               const BackgroundServiceRoots &roots,
                               const BackgroundServiceRunner &run, std::string &error);
// Switches a service off or on: records it, rewrites the boot hook, binds or
// removes the stubs and stops or starts it. result gets ok, id, disabled and running.
bool applyBackgroundServiceState(const BackgroundServiceInfo &info, bool disabled,
                                 const BackgroundServiceRoots &roots,
                                 const BackgroundServiceRunner &run, Json &result,
                                 std::string &error);

} // namespace service
} // namespace cleantv
