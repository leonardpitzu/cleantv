#pragma once

#include <string>
#include <vector>

namespace cleantv {

// Without leading and trailing whitespace, as isspace has it in the C locale
// (the daemon never changes locale): space, \t, \n, \v, \f and \r.
std::string trim(const std::string &value);
// ASCII case mapping: other bytes, UTF-8 among them, pass through unchanged.
std::string lower(std::string value);
std::string upper(std::string value);
bool contains(const std::string &text, const std::string &part);
bool contains(const std::vector<std::string> &values, const std::string &value);
// At most `count` UTF-8 characters, never cut inside one.
std::string firstCharacters(const std::string &text, size_t count);

} // namespace cleantv
