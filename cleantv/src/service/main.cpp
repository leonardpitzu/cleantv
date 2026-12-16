#include "service/stuck_child_reaper.hpp"
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
unsigned long parseNumber(const std::string &option, const std::string &value,
                          unsigned long lowest, unsigned long highest) {
    char *end = nullptr;
    errno = 0;
    const unsigned long parsed = std::strtoul(value.c_str(), &end, 10);
    if (errno || !end || *end || value.empty() || value[0] == '-' || parsed < lowest ||
        parsed > highest)
        throw std::runtime_error(option + " must be between " + std::to_string(lowest) +
                                 " and " + std::to_string(highest));
    return parsed;
}
} // namespace

// The watchdog's helper: kills the daemon's children that are stuck before exec.
int main(int argc, char **argv) {
    using namespace cleantv;
    try {
        const char *const usage =
            "cleantv-service reap-stuck-children --pid PID [--proc-root path] [--settle-ms ms]";
        if (argc < 2 || std::string(argv[1]) != "reap-stuck-children")
            throw std::runtime_error(usage);
        std::string procRoot = "/proc";
        pid_t parentPid = 0;
        unsigned settleMs = 3000;
        for (int i = 2; i < argc; ++i) {
            const std::string arg = argv[i];
            if (i + 1 >= argc)
                throw std::runtime_error(usage);
            const std::string value = argv[++i];
            if (arg == "--proc-root")
                procRoot = value;
            else if (arg == "--pid")
                parentPid = static_cast<pid_t>(parseNumber(
                    arg, value, 2, static_cast<unsigned long>(std::numeric_limits<pid_t>::max())));
            else if (arg == "--settle-ms")
                settleMs = static_cast<unsigned>(parseNumber(arg, value, 0, 30000));
            else
                throw std::runtime_error("Unknown argument: " + arg);
        }
        if (parentPid == 0)
            throw std::runtime_error(usage);
        std::vector<service::ReapedChild> reaped;
        std::string error;
        if (!service::reapStuckChildren(procRoot, parentPid, settleMs, reaped, &error))
            throw std::runtime_error(error.empty()
                ? "could not inspect or kill stuck child processes" : error);
        for (const service::ReapedChild &child : reaped)
            std::printf("child %lld stuck before exec (%s) - killed it\n",
                        static_cast<long long>(child.pid), child.location.c_str());
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "cleanTV service: %s\n", error.what());
        return 1;
    }
}
