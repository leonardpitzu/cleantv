#pragma once

#include "daemon/logger.hpp"
#include <mutex>
#include <string>
#include <vector>

// A logger that keeps the lines it writes, for tests that check what was
// logged. Lines can arrive from the event loop's threads.
struct LogCapture {
    explicit LogCapture(const char *level = "info") : logger(options(level, this)) {}

    bool has(const std::string &fragment) {
        std::lock_guard<std::mutex> lock(mutex);
        for (const std::string &line : lines)
            if (line.find(fragment) != std::string::npos)
                return true;
        return false;
    }

    std::mutex mutex;
    std::vector<std::string> lines;
    cleantv::daemon::Logger logger;

  private:
    static cleantv::daemon::LoggerOptions options(const char *level, LogCapture *capture) {
        cleantv::daemon::LoggerOptions loggerOptions;
        loggerOptions.environmentLevel = level;
        loggerOptions.sink = [capture](cleantv::daemon::LogLevel, const std::string &line, bool) {
            std::lock_guard<std::mutex> lock(capture->mutex);
            capture->lines.push_back(line);
        };
        return loggerOptions;
    }
};
