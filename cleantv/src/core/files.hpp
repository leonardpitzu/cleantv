#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <sys/types.h>

namespace cleantv {

// The directory part of path: "." for a bare name, "/" for a file at the root.
std::string directoryOf(const std::string &path);
// The part of path after its last slash.
std::string fileNameOf(const std::string &path);
// An absolute path under a test root: rooted("/tmp/t/", "/etc/issue") is "/tmp/t/etc/issue".
// An empty root or "/" leaves the path as it is.
std::string rooted(const std::string &root, const std::string &absolute);
bool exists(const std::string &path);
// "<action> <path>: <strerror(errno)>", the error text of a failed system call.
std::string systemError(const std::string &action, const std::string &path);

// Creates path and its missing parents with mode. A path that exists but is not a
// directory is an error.
bool ensureDirectory(const std::string &path, std::string *error = nullptr, mode_t mode = 0700);

enum class ReadStatus { Ok, Missing, Error };
constexpr size_t kReadLimit = 8 * 1024 * 1024;
// The whole of a regular file of at most limit bytes; procfs files, which report size
// zero, are read to their end. Missing only when the file does not exist.
ReadStatus readFile(const std::string &path, std::string &contents, std::string *error = nullptr,
                    size_t limit = kReadLimit);
// readFile for a file the daemon wrote itself: a symlink planted in its place is refused.
ReadStatus readOwnFile(const std::string &path, std::string &contents, std::string *error = nullptr,
                       size_t limit = kReadLimit);
// The file's contents, or "" when it cannot be read.
std::string readText(const std::string &path, size_t limit = kReadLimit);
// readText without surrounding whitespace, for one-value files under /proc, /sys and the data root.
std::string readTrimmed(const std::string &path);

// fsync on the directory itself, so that a rename or a new file in it outlasts a power cut.
bool syncDirectory(const std::string &directory, std::string *error = nullptr);

struct WriteOptions {
    WriteOptions(mode_t file = 0600, mode_t directory = 0700)
        : fileMode(file), directoryMode(directory) {}
    mode_t fileMode;
    // For parent directories the write has to create.
    mode_t directoryMode;
    // Runs after the temporary file is synced and before it replaces path, so a test can
    // interrupt the write there.
    std::function<void()> beforeCommit;
};
// Replaces path so that a reader, or the file after a power cut, has either the old contents
// or the new, never part of them: a synced temporary file is renamed over it.
bool writeAtomic(const std::string &path, const std::string &contents, std::string *error = nullptr,
                 const WriteOptions &options = WriteOptions());

} // namespace cleantv
