#include "daemon/logger.hpp"
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

using namespace cleantv;
using namespace cleantv::daemon;

namespace {
void check(bool condition, const std::string &message) {
    if (!condition)
        throw std::runtime_error(message);
}

struct SinkLine {
    LogLevel level;
    std::string line;
    bool flushed;
};

void testLevelPrecedenceAndFiltering() {
    std::vector<SinkLine> output;
    LoggerOptions options;
    options.environmentLevel = "debug";
    options.configLevel = "quiet";
    options.sink = [&output](LogLevel level, const std::string &line, bool flush) {
        output.push_back({level, line, flush});
    };
    Logger logger(options);
    logger.debug("diagnostic");
    logger.info("ready");
    logger.warning("slow response");
    logger.error("request failed");
    check(output.size() == 4,
          "environment verbosity should override the config file");
    check(output[0].flushed && output[1].flushed && output[2].flushed && output[3].flushed,
          "every line should flush immediately, so cleantv.log is current while the server runs");

    LoggerOptions quietOptions;
    quietOptions.environmentLevel = "quiet";
    quietOptions.configLevel = "quiet";
    quietOptions.sink = [&output](LogLevel level, const std::string &line, bool flush) {
        output.push_back({level, line, flush});
    };
    Logger quiet(quietOptions);
    const size_t before = output.size();
    quiet.info("hidden");
    quiet.debug("hidden too");
    quiet.warning("retained");
    check(output.size() == before + 1,
          "quiet should retain warnings/errors but suppress info/debug");
}

void testMessageBound() {
    std::vector<std::string> lines;
    LoggerOptions options;
    options.sink = [&lines](LogLevel, const std::string &line, bool) { lines.push_back(line); };
    Logger logger(options);
    logger.info(std::string(20 * 1024, 'x'));
    check(lines.size() == 1 && lines[0].size() < 17 * 1024 &&
              lines[0].find("[truncated]") != std::string::npos,
          "oversized messages should be truncated");
}
} // namespace

int main() {
    try {
        testLevelPrecedenceAndFiltering();
        testMessageBound();
        return 0;
    } catch (const std::exception &error) {
        fprintf(stderr, "logger test failed: %s\n", error.what());
        return 1;
    }
}
