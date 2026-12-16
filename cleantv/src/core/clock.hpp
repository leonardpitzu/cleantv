#pragma once

#include <string>

namespace cleantv {

// Milliseconds since the epoch. The wall clock moves when NTP or the TV sets it, so intervals
// are measured with monotonicMilliseconds.
long long wallMilliseconds();
long long monotonicMilliseconds();
// "2026-05-01T12:00:00.000Z" in UTC; the epoch for a time that has none.
std::string isoTimestamp(double milliseconds);

} // namespace cleantv
