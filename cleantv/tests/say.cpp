#include "domain/say.hpp"
#include <cstdio>
#include <stdexcept>
#include <string>

using namespace cleantv;

namespace {
unsigned checks = 0;

void check(bool value, const char *message) {
    ++checks;
    if (!value)
        throw std::runtime_error(message);
}
} // namespace

int main() {
    try {
        check(say::fill("The update failed: {error}", Json::parse("{\"error\":\"disk full\"}")) ==
                  "The update failed: disk full",
              "Message placeholder substitution");
        check(say::fill("The update failed: {error}", Json::object()) ==
                  "The update failed: {error}",
              "Missing placeholder remains intact");
        check(say::fill("{name} is running", Json::parse("{\"name\":\"Diagnostics uploader\"}")) ==
                  "Diagnostics uploader is running",
              "Nested message text substitution");
        check(say::list({}) == "" && say::list({"Only"}) == "Only" &&
                  say::list({"Terms", "Privacy", "Ads"}) == "Terms, Privacy and Ads",
              "Natural-language lists");


        std::printf("%u native message checks passed\n", checks);
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
