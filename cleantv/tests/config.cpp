#include "daemon/config.hpp"
#include "daemon/json_file.hpp"
#include <chrono>
#include <cstdlib>
#include <dirent.h>
#include <fstream>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

using namespace cleantv;
using namespace cleantv::daemon;

namespace {
void check(bool condition, const std::string &message) {
    if (!condition)
        throw std::runtime_error(message);
}

std::string temporaryDirectory() {
    char path[] = "/tmp/cleantv-config-XXXXXX";
    char *created = mkdtemp(path);
    if (!created)
        throw std::runtime_error("could not create test directory");
    return created;
}

void writeFile(const std::string &path, const std::string &contents, mode_t mode = 0600) {
    std::ofstream output(path.c_str(), std::ios::binary);
    output << contents;
    output.close();
    check(output.good(), "could not write test config " + path);
    check(chmod(path.c_str(), mode) == 0, "could not set test config mode");
}

void removeDirectory(const std::string &path) {
    DIR *directory = opendir(path.c_str());
    if (directory) {
        struct dirent *entry;
        while ((entry = readdir(directory)) != nullptr) {
            std::string name = entry->d_name;
            if (name == "." || name == "..")
                continue;
            unlink((path + "/" + name).c_str());
        }
        closedir(directory);
    }
    rmdir(path.c_str());
}

ConfigLoadOptions optionsFor(const std::string &root) {
    ConfigLoadOptions options;
    options.primaryPath = root + "/primary.json";
    options.fallbackPath = root + "/config.json";
    return options;
}

void testDefaultsAndFirstSavePath(const std::string &root) {
    ConfigLoadResult result = ConfigLoader::load(optionsFor(root));
    check(!result.loaded, "missing config should leave defaults active");
    check(result.path == root + "/primary.json", "fresh install should write to primary path");
    check(result.config.port == 8080, "the default port changed");
}

void testPrimaryPrecedenceAndMode(const std::string &root) {
    ConfigLoadOptions options = optionsFor(root);
    writeFile(options.primaryPath,
              "{\"port\":9090,"
              "\"apps\":{\"custom\":7},\"extra\":\"retained\"}",
              0644);
    writeFile(options.fallbackPath, "{\"port\":8081}");

    ConfigLoadResult result = ConfigLoader::load(options);
    struct stat info;
    check(result.loaded && result.path == options.primaryPath,
          "primary config should win over fallback");
    check(result.config.port == 9090, "the configured port was not read");
    check(result.config.document["extra"].string() == "retained" &&
              result.config.document["apps"]["custom"].number() == 7,
          "unknown config fields should remain available for round-trip callers");
    check(stat(options.primaryPath.c_str(), &info) == 0 && (info.st_mode & 0777) == 0600,
          "loaded config should be tightened to mode 0600");
}

void testMalformedPrimaryFallsBack(const std::string &root) {
    ConfigLoadOptions options = optionsFor(root);
    writeFile(options.primaryPath, "{invalid json");
    writeFile(options.fallbackPath, "{\"port\":8081}", 0644);
    ConfigLoadResult result = ConfigLoader::load(options);
    struct stat info;
    check(result.loaded && result.path == options.fallbackPath && result.config.port == 8081,
          "malformed primary should allow the fallback config to load");
    check(stat(options.fallbackPath.c_str(), &info) == 0 && (info.st_mode & 0777) == 0600,
          "fallback config should be tightened to mode 0600");
}

void testOverrideDoesNotUseFallback(const std::string &root) {
    ConfigLoadOptions options = optionsFor(root);
    options.overridePath = root + "/override.json";
    writeFile(options.fallbackPath, "{\"port\":8081}");
    ConfigLoadResult missing = ConfigLoader::load(options);
    check(!missing.loaded && missing.path == options.overridePath && missing.config.port == 8080,
          "explicit config path should suppress fallback lookup");

    writeFile(options.overridePath, "{\"port\":70000}");
    ConfigLoadResult invalidValues = ConfigLoader::load(options);
    check(invalidValues.loaded && invalidValues.path == options.overridePath &&
              invalidValues.config.port == 8080,
          "invalid typed values should leave safe defaults");
    check(invalidValues.warnings.size() >= 1,
          "invalid typed values should produce actionable warnings");
}

void testDataDirectorySeam(const std::string &root) {
    const std::string directory = root + "/native-data";
    const char *previous = std::getenv("CLEANTV_DATA_DIR");
    const bool hadPrevious = previous != nullptr;
    const std::string oldValue = previous ? previous : "";
    check(setenv("CLEANTV_DATA_DIR", directory.c_str(), 1) == 0,
          "could not set data directory test seam");
    ConfigLoadOptions options;
    int restoreResult =
        hadPrevious ? setenv("CLEANTV_DATA_DIR", oldValue.c_str(), 1) : unsetenv("CLEANTV_DATA_DIR");
    check(restoreResult == 0, "could not restore data directory test seam");
    check(options.primaryPath == directory + "/config.json",
          "CLEANTV_DATA_DIR should relocate the native config path");
    check(options.fallbackPath == "./config.json",
          "relocating the data directory should preserve the local fallback path");
}

void testSettingsWritePreservesConfig(const std::string &root) {
    const std::string path = root + "/settings.json";
    writeFile(path,
              "{\"token\":\"kept\",\"mqtt\":{\"password\":\"previous\","
              "\"privateExtension\":\"keep\"},\"device\":{\"custom\":7},"
              "\"custom\":{\"owner\":\"user\"}}",
              0644);
    ConfigStore store(path);
    std::string error;
    Json patch = Json::parse("{\"mqtt\":{\"host\":\"broker.local\",\"port\":1883},"
                             "\"device\":{\"name\":\"Living Room\"}}");
    check(store.writeSettings(patch, &error), "settings write failed: " + error);
    JsonFileResult saved = JsonFile(path).load();
    check(saved.found && saved.value["token"].string() == "kept" &&
              saved.value["custom"]["owner"].string() == "user" &&
              saved.value["mqtt"]["privateExtension"].string() == "keep" &&
              saved.value["mqtt"]["password"].string() == "previous" &&
              saved.value["mqtt"]["host"].string() == "broker.local" &&
              saved.value["device"]["custom"].number() == 7 &&
              saved.value["device"]["name"].string() == "Living Room",
          "settings write did not merge into the existing config");
    struct stat info;
    check(stat(path.c_str(), &info) == 0 && (info.st_mode & 0777) == 0600,
          "settings write did not keep config permissions private");
    check(!store.writeSettings(Json::parse("{\"mqtt\":[]}"), &error) && !error.empty(),
          "a settings patch without mqtt and device objects was accepted");

    // Two saves at once, as two HTTP workers would make them, each keep their change.
    auto saveRepeatedly = [&store](const char *patchText, std::string *saveError) {
        bool allSaved = true;
        for (int round = 0; round < 20; ++round)
            allSaved = store.writeSettings(Json::parse(patchText), saveError) && allSaved;
        return allSaved;
    };
    bool firstSaved = false, secondSaved = false;
    std::string firstError, secondError;
    std::thread first([&]() {
        firstSaved = saveRepeatedly("{\"mqtt\":{\"username\":\"user\"},\"device\":{}}", &firstError);
    });
    std::thread second([&]() {
        secondSaved = saveRepeatedly("{\"mqtt\":{},\"device\":{\"id\":\"den\"}}", &secondError);
    });
    first.join();
    second.join();
    saved = JsonFile(path).load();
    check(firstSaved && secondSaved && saved.value["mqtt"]["username"].string() == "user" &&
              saved.value["device"]["id"].string() == "den",
          "concurrent settings saves lost an update: " + firstError + secondError);
}

void testJsonParserFuzz(const std::string &root) {
    check(!Json::parse("{\"port\":8080} trailing").valid(),
          "JSON parser accepted trailing non-whitespace bytes");
    check(!Json::parse(std::string("{\"port\":8080}\0x", 15)).valid(),
          "JSON parser accepted embedded NUL/trailing bytes");
    check(Json::parse("{ \"port\": 8080 }\n\t").valid(),
          "JSON parser rejected legal trailing whitespace");

    uint32_t state = 0x4f1bbcdcU;
    for (size_t sample = 0; sample < 2048; ++sample) {
        state = state * 1664525U + 1013904223U;
        const size_t length = state % 257;
        std::string bytes(length, '\0');
        for (size_t i = 0; i < length; ++i) {
            state = state * 1664525U + 1013904223U;
            bytes[i] = static_cast<char>(state >> 24);
        }
        Json parsed = Json::parse(bytes);
        if (parsed.valid())
            check(Json::parse(parsed.dump()).valid(),
                  "valid random JSON did not survive a dump/parse round trip");
    }
    check(!Json::parse(std::string(8 * 1024 * 1024 + 1, 'x')).valid(),
          "JSON parser accepted input above its size limit");

    ConfigLoadOptions options = optionsFor(root);
    const char *samples[] = {"{}",
                             "[]",
                             "null",
                             "{\"port\":true}",
                             "{\"port\":0}",
                             "{\"port\":65536}",
                             "{\"apps\":[]}",
                             "{invalid",
                             "{\"port\":8080} trailing"};
    for (const char *sample : samples) {
        writeFile(options.primaryPath, sample);
        ConfigLoadResult result = ConfigLoader::load(options);
        check(result.config.port >= 1 && result.config.port <= 65535,
              "config parser emitted an out-of-range port");
    }
}
} // namespace

int main() {
    try {
        std::string root = temporaryDirectory();
        testDefaultsAndFirstSavePath(root);
        testPrimaryPrecedenceAndMode(root);
        testMalformedPrimaryFallsBack(root);
        testOverrideDoesNotUseFallback(root);
        testDataDirectorySeam(root);
        testSettingsWritePreservesConfig(root);
        testJsonParserFuzz(root);
        removeDirectory(root);
        return 0;
    } catch (const std::exception &error) {
        fprintf(stderr, "config test failed: %s\n", error.what());
        return 1;
    }
}
