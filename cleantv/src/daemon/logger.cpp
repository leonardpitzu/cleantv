#include "daemon/logger.hpp"
#include "core/clock.hpp"
#include "core/text.hpp"
#include <chrono>
#include <cstdlib>
#include <iostream>

namespace cleantv {
namespace daemon {
namespace {
const size_t kMaximumMessageBytes = 16 * 1024;

const char *tag(LogLevel level) {
    switch (level) {
    case LogLevel::Debug: return "DBG";
    case LogLevel::Info: return "INFO";
    case LogLevel::Warning: return "WARN";
    case LogLevel::Error: return "ERR";
    }
    return "INFO";
}

std::string boundedMessage(const std::string &message) {
    if (message.size() <= kMaximumMessageBytes)
        return message;
    return message.substr(0, kMaximumMessageBytes - 14) + " [truncated]";
}

void defaultSink(LogLevel level, const std::string &line, bool flush) {
    std::ostream &stream = level == LogLevel::Warning || level == LogLevel::Error
                               ? std::cerr : std::cout;
    stream << line << '\n';
    if (flush)
        stream.flush();
}
} // namespace

Logger::Logger(LoggerOptions options) : options_(std::move(options)) {
    std::string environmentLevel = options_.environmentLevel;
    if (environmentLevel.empty()) {
        const char *environment = std::getenv("CLEANTV_LOG_LEVEL");
        if (environment)
            environmentLevel = environment;
    }
    activeLevel_ = resolveLevel(environmentLevel, options_.configLevel);
}

std::string Logger::resolveLevel(const std::string &environmentLevel,
                                 const std::string &configLevel) {
    const std::string selected = environmentLevel.empty() ? configLevel : environmentLevel;
    return selected.empty() ? "info" : lower(selected);
}

bool Logger::enabled(LogLevel level) const {
    if (level == LogLevel::Error || level == LogLevel::Warning)
        return true;
    if (activeLevel_ == "quiet" || activeLevel_ == "error" || activeLevel_ == "warn")
        return false;
    if (level == LogLevel::Debug)
        return activeLevel_ == "debug";
    return true;
}

void Logger::write(LogLevel level, const std::string &message) {
    if (!enabled(level))
        return;

    const double monotonicSeconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const std::string line = isoTimestamp(static_cast<double>(wallMilliseconds())) + " [" +
                             std::to_string(monotonicSeconds) + "] [" + tag(level) + "] " +
                             boundedMessage(message);
    // Every line is flushed: on the TV stdout is cleantv.log, which a file stream buffers in full,
    // so unflushed info lines reached it only when the server stopped (and not at all on a
    // crash), after the warnings that stderr had already written.
    std::lock_guard<std::mutex> sinkLock(sinkMutex_);
    if (options_.sink)
        options_.sink(level, line, true);
    else
        defaultSink(level, line, true);
}

void Logger::debug(const std::string &message) { write(LogLevel::Debug, message); }
void Logger::info(const std::string &message) { write(LogLevel::Info, message); }
void Logger::warning(const std::string &message) { write(LogLevel::Warning, message); }
void Logger::error(const std::string &message) { write(LogLevel::Error, message); }

} // namespace daemon
} // namespace cleantv
