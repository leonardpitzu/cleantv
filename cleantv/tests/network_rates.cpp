#include "service/network_rates.hpp"
#include <cstdio>
#include <stdexcept>

using namespace cleantv;
using namespace cleantv::service;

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
        SystemNetworkRates rates;
        Json value = rates.sample(0, {"eth0", 1000, 2000});
        check(!value.valid(), "The first read establishes a network baseline");

        value = rates.sample(2000, {"eth0", 3000, 4000});
        check(value["rx"].number() == 1000 && value["tx"].number() == 1000,
              "Rates use the elapsed time since the previous sample");
        value = rates.sample(4000, {"eth0", 5000, 3500});
        check(value["rx"].number() == 1000 && value["tx"].number() == -250,
              "A TX counter that went back gives a negative rate");
        value = rates.sample(6000, {"eth0", 6000, 3499});
        check(value["rx"].number() == 500 && value["tx"].number() == 0,
              "Negative half rates use JavaScript-compatible rounding");

        value = rates.sample(8000, {"wlan0", 100, 100});
        check(!value.valid(), "Changing interfaces resets the rate");
        value = rates.sample(10000, {"wlan0", 50, 200});
        check(!value.valid(), "RX counter resets suppress the rate and establish a new baseline");
        value = rates.sample(12000, {"wlan0", 150, 400});
        check(value["rx"].number() == 50 && value["tx"].number() == 100,
              "Rate sampling resumes after a counter reset");
        value = rates.sample(12000, {"wlan0", 250, 500});
        check(!value.valid(), "A sample at the same instant gives no rate");

        std::printf("%u network rate checks passed\n", checks);
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
