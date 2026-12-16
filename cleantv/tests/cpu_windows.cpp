#include "service/cpu_windows.hpp"
#include <cstdio>
#include <stdexcept>
#include <vector>

using namespace cleantv;
using namespace cleantv::service;

namespace {
unsigned checks = 0;
void check(bool value, const char *message) {
    ++checks;
    if (!value)
        throw std::runtime_error(message);
}

std::vector<CpuCoreTicks> pair(uint64_t total0, uint64_t idle0,
                               uint64_t total1, uint64_t idle1) {
    return {{"0", total0, idle0}, {"1", total1, idle1}};
}
} // namespace

int main() {
    try {
        SystemCpuWindows windows;
        Json result = windows.sample(2, pair(100, 80, 100, 60));
        check(result["cores"].isObject() && result["cores"].size() == 0 &&
                  !result["overall"].isNumber(),
              "First sample establishes the baseline");

        result = windows.sample(2, pair(200, 130, 300, 160));
        check(result["cores"]["0"].number() == 50 &&
                  result["cores"]["1"].number() == 50 &&
                  result["overall"].number() == 38,
              "Per-core and overall values match the Node CPU window calculation");

        result = windows.sample(4, {{"0", 300, 220}, {"2", 200, 100}});
        check(result["cores"].has("0") && !result["cores"].has("1") &&
                  result["cores"]["0"].number() == 10 &&
                  !result["cores"].has("2") && result["overall"].number() == 3,
              "Newly online cores are skipped and total core count remains the denominator");
        result = windows.sample(4, {{"0", 10, 5}, {"2", 220, 110}});
        check(!result["cores"].has("0") && result["cores"]["2"].number() == 50,
              "Reset counters are skipped while a newly sampled core becomes measurable");

        Json last = windows.sample(4, {});
        check(last.dump() == result.dump(), "Empty reads preserve the last valid sample");
        std::printf("%u CPU window checks passed\n", checks);
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
