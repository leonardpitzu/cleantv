#pragma once

#include "core/json.hpp"
#include <cstddef>
#include <functional>
#include <string>

namespace cleantv {
struct JsonFileResult {
    Json value;
    bool found = false;
    std::string error;
};

// A small crash-safe JSON file store for daemon-owned state. Writes replace
// the file atomically, so a crash leaves the old value or the new one.
class JsonFile {
  public:
    explicit JsonFile(std::string path, size_t maxBytes = 8 * 1024 * 1024);

    JsonFileResult load() const;
    // The optional hook runs after the temporary file is synced and before it
    // replaces the committed file. It allows deterministic interruption tests.
    bool save(const Json &value, std::string *error = nullptr,
              const std::function<void()> &beforeCommit = std::function<void()>()) const;

  private:
    std::string path_;
    size_t maxBytes_;
};
} // namespace cleantv
