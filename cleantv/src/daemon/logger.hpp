#pragma once

#include <functional>
#include <mutex>
#include <string>

namespace cleantv {
namespace daemon {
enum class LogLevel { Debug, Info, Warning, Error };

struct LoggerOptions {
    std::string environmentLevel;
    std::string configLevel = "info";
    // The sink receives one unprefixed line and whether it should be flushed.
    // It can enqueue output when synchronous console I/O is unsuitable.
    std::function<void(LogLevel, const std::string &, bool)> sink;
};

class Logger {
  public:
    explicit Logger(LoggerOptions options = LoggerOptions());

    bool enabled(LogLevel level) const;
    void write(LogLevel level, const std::string &message);
    void debug(const std::string &message);
    void info(const std::string &message);
    void warning(const std::string &message);
    void error(const std::string &message);

    static std::string resolveLevel(const std::string &environmentLevel,
                                    const std::string &configLevel);

  private:
    LoggerOptions options_;
    std::string activeLevel_;
    std::mutex sinkMutex_;
};
} // namespace daemon
} // namespace cleantv
