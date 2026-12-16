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
    Json value;
    ReadStatus current = readOwnFile(path_, contents, &error, maxBytes_);
    if (current == ReadStatus::Ok) {
        value = Json::parse(contents);
        if (value.valid()) {
            result.value = value;
            result.found = true;
            return result;
        }
        error = path_ + " contains invalid JSON";
        if (!quarantine(path_, &result.error))
            return result;
        result.error = error;
    } else if (current == ReadStatus::Error) {
        result.error = error;
        return result;
    }

    const std::string backup = path_ + ".last-good";
    std::string backupContents, backupError;
    ReadStatus previous = readOwnFile(backup, backupContents, &backupError, maxBytes_);
    if (previous == ReadStatus::Ok) {
        value = Json::parse(backupContents);
        if (value.valid()) {
            result.value = value;
            result.found = true;
            result.recovered = true;
            result.error.clear();
            std::string restoreError;
            if (!writeAtomic(path_, backupContents, &restoreError))
                result.error = restoreError;
            return result;
        }
        backupError = backup + " contains invalid JSON";
        if (!quarantine(backup, &result.error))
            return result;
    } else if (previous == ReadStatus::Error) {
        result.error = backupError;
        return result;
    }
    if (result.error.empty() && !backupError.empty())
        result.error = backupError;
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

    std::string previousContents, readError;
    ReadStatus previous = readOwnFile(path_, previousContents, &readError, maxBytes_);
    if (previous == ReadStatus::Error) {
        if (error)
            *error = readError;
        return false;
    }
    if (previous == ReadStatus::Ok) {
        if (Json::parse(previousContents).valid()) {
            if (!writeAtomic(path_ + ".last-good", previousContents, error))
                return false;
        } else if (!quarantine(path_, error)) {
            return false;
        }
    }
    WriteOptions options;
    options.beforeCommit = beforeCommit;
    return writeAtomic(path_, contents, error, options);
}

} // namespace cleantv
