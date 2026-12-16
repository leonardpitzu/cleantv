#include "daemon/config.hpp"
#include "core/files.hpp"
#include "daemon/json_file.hpp"
#include "daemon/paths.hpp"
#include <cerrno>
#include <cmath>
#include <mutex>
#include <sys/stat.h>
#include <utility>

namespace cleantv {
namespace daemon {
ConfigLoadOptions::ConfigLoadOptions() : fallbackPath("./config.json") {
    primaryPath = dataDirectory();
    if (!primaryPath.empty() && primaryPath[primaryPath.size() - 1] != '/')
        primaryPath += '/';
    primaryPath += "config.json";
}

namespace {

void applyDocument(const Json &document, ServerConfig &config, std::vector<std::string> &warnings,
                   const std::string &path) {
    if (!document.isObject())
        return;
    config.document = document;

    const Json value = document["port"];
    if (value.valid()) {
        if (value.isNumber() && std::isfinite(value.number()) &&
            std::floor(value.number()) == value.number() && value.number() >= 1 &&
            value.number() <= 65535) {
            config.port = static_cast<int>(value.number());
        } else {
            warnings.push_back("config: ignored invalid port in " + path);
        }
    }

}

bool tightenPermissions(const std::string &path, std::string &error) {
    struct stat info;
    if (stat(path.c_str(), &info) != 0) {
        error = "could not inspect permissions";
        return false;
    }
    if ((info.st_mode & 0777) == 0600)
        return true;
    if (chmod(path.c_str(), 0600) != 0) {
        error = "could not set permissions to 0600";
        return false;
    }
    return true;
}

} // namespace

ConfigLoadResult ConfigLoader::load(const ConfigLoadOptions &options) {
    ConfigLoadResult result;
    result.path = options.overridePath.empty() ? options.primaryPath : options.overridePath;

    std::vector<std::string> paths;
    if (!options.overridePath.empty()) {
        paths.push_back(options.overridePath);
    } else {
        paths.push_back(options.primaryPath);
        if (options.fallbackPath != options.primaryPath)
            paths.push_back(options.fallbackPath);
    }

    for (const std::string &path : paths) {
        struct stat info;
        if (stat(path.c_str(), &info) != 0) {
            if (errno != ENOENT)
                result.warnings.push_back("config: could not inspect " + path);
            continue;
        }

        std::string contents;
        std::string error;
        if (readFile(path, contents, &error) != ReadStatus::Ok) {
            result.warnings.push_back("config: " + error);
            continue;
        }

        Json document = Json::parse(contents);
        if (!document.valid()) {
            result.warnings.push_back("config: invalid JSON in " + path);
            continue;
        }

        result.path = path;
        result.loaded = true;
        applyDocument(document, result.config, result.warnings, path);
        if (!tightenPermissions(path, error))
            result.warnings.push_back("config: " + error + " at " + path);
        break;
    }
    return result;
}

ConfigStore::ConfigStore(std::string path) : path_(std::move(path)) {}

bool ConfigStore::writeSettings(const Json &patch, std::string *error) const {
    if (error)
        error->clear();
    if (!patch.isObject() || !patch["mqtt"].isObject() || !patch["device"].isObject()) {
        if (error)
            *error = "settings patch is invalid";
        return false;
    }
    // civetweb's workers can save at the same time; each must read what the last one wrote.
    static std::mutex saving;
    std::lock_guard<std::mutex> guard(saving);
    JsonFile store(path_);
    JsonFileResult loaded = store.load();
    if (!loaded.error.empty()) {
        if (error)
            *error = loaded.error;
        return false;
    }
    Json document = loaded.found ? loaded.value : Json::object();
    if (!document.isObject()) {
        if (error)
            *error = "config document must be a JSON object";
        return false;
    }
    const char *const sections[] = {"mqtt", "device"};
    for (const char *section : sections) {
        Json existing = document[section];
        if (!existing.isObject()) existing = Json::object();
        const Json changes = patch[section];
        for (const std::string &key : changes.keys())
            existing.set(key, changes[key]);
        document.set(section, existing);
    }
    return store.save(document, error);
}

} // namespace daemon
} // namespace cleantv
