#pragma once

#include "core/json.hpp"

namespace cleantv {
namespace daemon {

// The Home Assistant entities discovery publishes, in order.
Json haEntityCatalogue();

struct HaEntityFilterResult {
    Json published;
    Json withheld;
};

// Apply the hardware, firmware and user-preference rules from ha.js while
// retaining the source order used for discovery and retained-topic cleanup.
HaEntityFilterResult filterHaEntityCatalogue(const Json &catalogue,
                                             const Json &capabilities);

} // namespace daemon
} // namespace cleantv
