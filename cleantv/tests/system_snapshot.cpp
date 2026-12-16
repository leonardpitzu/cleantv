// Prints the system snapshot the daemon reads in-process, for system_metrics.py to
// check against a fixture root.
#include "service/system_metrics.hpp"
#include <cstdio>

int main(int argc, char **argv) {
    if (argc != 3) {
        std::fprintf(stderr, "native-system-snapshot ROOT DATA_ROOT\n");
        return 1;
    }
    std::puts(cleantv::service::collectSystem(argv[1], argv[2]).dump().c_str());
    return 0;
}
