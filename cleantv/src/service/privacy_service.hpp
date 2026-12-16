#pragma once

#include <string>
#include <vector>

namespace cleantv {
namespace service {

// True only when the named LS2 service is declared on-demand and its program
// is not currently the first argument of any process under procRoot.
bool privacyServiceWouldStart(const std::string &systemRoot,
                              const std::string &procRoot,
                              const std::string &serviceName);

// The consent keys LG's ACR binary names (acrAllowed, and acrOnAllowed where the
// TV has it); acrAllowed when it names neither. The binary is large and does
// not change while the TV runs, so it is read once per process and root.
std::vector<std::string> acrConsentKeys(const std::string &systemRoot);

// The first argument of each process, matching `ps -eo args`'s command word.
std::vector<std::string> privacyProcessFirstArguments(const std::string &procRoot);

} // namespace service
} // namespace cleantv
