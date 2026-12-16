#include "daemon/json_file.hpp"
#include "core/files.hpp"
#include <algorithm>
#include <atomic>
#include <sstream>
#include <unistd.h>
#include <utility>

namespace cleantv {
namespace {
std::atomic<unsigned long> quarantineSequence(0);

bool quarantine(const std::string &path, std::string *error) {
    std::ostringstream suffix;
    suffix << path << ".corrupt." << static_cast<long>(getpid()) << "."
           << quarantineSequence.fetch_add(1);
    std::string destination = suffix.str();
    if (rename(path.c_str(), destination.c_str()) != 0) {
        if (error)
            *error = systemError("quarantine", path);
        return false;
    }
    return syncDirectory(directoryOf(path), error);
}

} // namespace

JsonFile::JsonFile(std::string path, size_t maxBytes)
    : path_(std::move(path)), maxBytes_(std::min(maxBytes, static_cast<size_t>(8 * 1024 * 1024))) {}

JsonFileResult JsonFile::load() const {
    JsonFileResult result;
    std::string contents, error;
    const ReadStatus current = readOwnFile(path_, contents, &error, maxBytes_);
    if (current == ReadStatus::Error) {
        result.error = error;
        return result;
    }
    if (current != ReadStatus::Ok)
        return result;
    const Json value = Json::parse(contents);
    if (value.valid()) {
        result.value = value;
        result.found = true;
        return result;
    }
    // Set aside rather than overwritten by the next save, so a hand-edited file
    // with a typo is not lost.
    result.error = path_ + " contains invalid JSON";
    std::string quarantineError;
    if (!quarantine(path_, &quarantineError))
        result.error = quarantineError;
    return result;
}

bool JsonFile::save(const Json &value, std::string *error,
                    const std::function<void()> &beforeCommit) const {
    if (!value.valid()) {
        if (error)
            *error = "cannot save an invalid JSON value";
        return false;
    }
    std::string contents = value.dump() + "\n";
    if (contents.size() > maxBytes_) {
        if (error)
            *error = "JSON value exceeds the file size limit";
        return false;
    }
    // The files live in flash: an unchanged value is not written again.
    std::string previousContents;
    if (readOwnFile(path_, previousContents, nullptr, maxBytes_) == ReadStatus::Ok &&
        previousContents == contents)
        return true;
    WriteOptions options;
    options.beforeCommit = beforeCommit;
    return writeAtomic(path_, contents, error, options);
}

} // namespace cleantv
