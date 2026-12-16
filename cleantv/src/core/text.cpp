#include "core/text.hpp"

#include <algorithm>
#include <cctype>

namespace cleantv {

std::string trim(const std::string &value) {
    size_t first = 0;
    size_t last = value.size();
    while (first < last && std::isspace(static_cast<unsigned char>(value[first])))
        ++first;
    while (last > first && std::isspace(static_cast<unsigned char>(value[last - 1])))
        --last;
    return value.substr(first, last - first);
}

std::string lower(std::string value) {
    for (char &character : value)
        if (character >= 'A' && character <= 'Z')
            character = static_cast<char>(character - 'A' + 'a');
    return value;
}

std::string upper(std::string value) {
    for (char &character : value)
        if (character >= 'a' && character <= 'z')
            character = static_cast<char>(character - 'a' + 'A');
    return value;
}

bool contains(const std::string &text, const std::string &part) {
    return text.find(part) != std::string::npos;
}

bool contains(const std::vector<std::string> &values, const std::string &value) {
    return std::find(values.begin(), values.end(), value) != values.end();
}

std::string firstCharacters(const std::string &text, size_t count) {
    size_t offset = 0;
    for (size_t characters = 0; offset < text.size() && characters < count; ++characters) {
        ++offset;
        while (offset < text.size() && (static_cast<unsigned char>(text[offset]) & 0xc0) == 0x80)
            ++offset;
    }
    return text.substr(0, offset);
}

} // namespace cleantv
