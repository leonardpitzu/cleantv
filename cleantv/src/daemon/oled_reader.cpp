#include "daemon/oled_reader.hpp"

#include "core/js_values.hpp"
#include "daemon/json_file.hpp"
#include "daemon/logger.hpp"
#include "daemon/luna.hpp"
#include "daemon/paths.hpp"

#include <thread>

namespace cleantv {
namespace daemon {

OledReader::OledReader(LunaClient &luna, std::string systemRoot, std::string savePath,
                       Json config, const std::atomic<unsigned long long> &writes,
                       Logger *logger)
    : luna_(luna), systemRoot_(std::move(systemRoot)), savePath_(std::move(savePath)),
      config_(std::move(config)), writes_(writes), logger_(logger) {}

bool OledReader::isOled() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (panel_ >= 0)
        return panel_ == 1;
    const Json forced = javascriptTruthy(config_["panel"]) ? config_["panel"]
                                                           : config_["device"]["panel"];
    if (javascriptTruthy(forced)) {
        panel_ = service::oledModel(javascriptString(forced)) ? 1 : 0;
        return panel_ == 1;
    }
    if (service::hasOledPanelTypeMarker(systemRoot_)) {
        panel_ = 1;
        return true;
    }
    LunaReply reply;
    const bool answered = callAndWait(
        luna_, "com.webos.service.tv.systemproperty/getSystemProperties",
        Json::object({{"keys", Json::array({Json::text("modelName")})}}), reply);
    std::string model = javascriptTruthy(reply.response["modelName"])
        ? javascriptString(reply.response["modelName"]) : std::string();
    // "webOS TV" is the placeholder telemetry sets when it could not read one.
    if (model == "webOS TV")
        model.clear();
    if (model.empty() && javascriptTruthy(config_["device"]["model"]))
        model = javascriptString(config_["device"]["model"]);
    // A lost answer at start must not settle the panel type for good.
    if (model.empty() && (!answered || !reply.response["returnValue"].boolean()))
        return false;
    panel_ = service::oledModel(model) || service::hasOledPanelRecords(systemRoot_) ? 1 : 0;
    return panel_ == 1;
}

Json OledReader::readProtections(bool &answered, bool &refused) {
    LunaReply gsr;
    answered = callAndWait(luna_, "com.webos.service.oledepl/getGlobalStressReduction",
                           Json::object(), gsr);
    refused = answered && !gsr.response["returnValue"].boolean();
    if (!answered || refused || !gsr.response["enable"].isBoolean())
        return Json();
    LunaReply tpc;
    // A reply that does not say enable is no answer: it must not read as off.
    const bool tpcKnown = callAndWait(luna_, "com.webos.service.oledepl/getTemporalPeakControl",
                                      Json::object(), tpc) &&
                          tpc.response["returnValue"].boolean() &&
                          tpc.response["enable"].isBoolean();
    return Json::object({
        {"gsr", Json::flag(gsr.response["enable"].boolean())},
        {"gsrStressCount", gsr.response["stressCount"].isNumber() ? gsr.response["stressCount"]
                                                                  : Json()},
        {"tpc", tpcKnown ? Json::flag(tpc.response["enable"].boolean()) : Json()},
    });
}

// LG's service answers "off" for a moment when an app starts (one 2 s sample in a
// poll of the B3, then "on" again), and a reading is held for 30 minutes, so a
// change from the last reading is asked again, up to three times 1.5 s apart, and
// kept only if it lasts. A change the owner made here is read after the write
// that made it, and asked again the same way.
Json OledReader::confirmedProtections(Json protections) {
    const Json last = cached_.liveProtections;
    const auto differs = [&last](const Json &reading) {
        for (const char *key : {"gsr", "tpc"})
            if (last[key].isBoolean() && reading[key].isBoolean() &&
                last[key].boolean() != reading[key].boolean())
                return true;
        return false;
    };
    for (int again = 0; again < 3 && last.isObject() && differs(protections); ++again) {
        std::this_thread::sleep_for(std::chrono::milliseconds(
            environmentNumber("CLEANTV_OLED_CONFIRM_MS", 1500)));
        bool answered = false, refused = false;
        const Json next = readProtections(answered, refused);
        if (!next.isObject())
            break;
        protections = next;
    }
    return protections;
}

// Where the oledepl service refuses, the system properties still carry the switches.
Json OledReader::protectionsFromProperties() {
    LunaReply reply;
    if (!callAndWait(luna_, "com.webos.service.tv.systemproperty/getProperties",
                     Json::object({{"keys", Json::array({Json::text("OledTPC"),
                                                         Json::text("OledGSR")})}}),
                     reply) ||
        !reply.response["returnValue"].boolean() || !reply.response["OledTPC"].valid())
        return Json();
    return Json::object({
        {"gsr", Json::flag(javascriptString(reply.response["OledGSR"]) == "true")},
        {"tpc", Json::flag(javascriptString(reply.response["OledTPC"]) == "true")},
        {"gsrStressCount", Json()},
    });
}

Json OledReader::stats(const Json &pictureSettings, const Json &powerState) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto now = std::chrono::steady_clock::now();
    const JsonFile saved(savePath_, 65536);
    // The Luna answers from the last session, so the panel's figures are there
    // for a server started while the TV is off.
    if (!loaded_) {
        loaded_ = true;
        const Json last = saved.load().value;
        if (last.isObject()) {
            cached_.systemProperties = last["systemProperties"];
            cached_.panelController = last["panelController"];
            cached_.displayStatus = last["displayStatus"];
            cached_.liveProtections = last["liveProtections"];
            restored_ = true;
        }
    }
    // The counters move by the hour and the protections when the owner sets them
    // (a write here reads them again at once), so they are read every 30 minutes
    // while the TV is on, once more as it goes off, and not at all while it is off.
    const bool on = !(powerState["systemOn"].isBoolean() && !powerState["systemOn"].boolean());
    const bool wentOff = !on && wasOn_;
    wasOn_ = on;
    const unsigned long long writes = writes_.load(std::memory_order_acquire);
    const auto refresh =
        std::chrono::seconds(environmentNumber("CLEANTV_OLED_CACHE_SECONDS", 1800));
    const bool haveReading = cachedAt_ != std::chrono::steady_clock::time_point();
    const bool due = !haveReading || writesSeen_ != writes || now - cachedAt_ >= refresh;
    if (!wentOff && (on ? !due : (haveReading || restored_))) {
        // The compensation state and the picture settings are files and settings
        // already read, so they are brought up to date on every read.
        service::OledCareSources sources = cached_;
        sources.systemRoot = systemRoot_;
        sources.isOled = true;
        if (javascriptTruthy(pictureSettings["screenShift"]) ||
            javascriptTruthy(pictureSettings["logoLuminanceAdjust"]))
            sources.pictureSettings = pictureSettings;
        cached_.pictureSettings = sources.pictureSettings;
        return service::oledStatsObject(sources);
    }

    service::OledCareSources sources;
    sources.systemRoot = systemRoot_;
    sources.isOled = true;
    sources.pictureSettings = pictureSettings;
    LunaReply properties;
    if (callAndWait(luna_, "com.webos.service.tv.systemproperty/getSystemProperties",
                    Json::object({{"keys", Json::array({Json::text("panelUsageTime"),
                                                        Json::text("lastCompensationTimestamp")})}}),
                    properties))
        sources.systemProperties = properties.response;
    if (!javascriptTruthy(sources.systemProperties["panelUsageTime"])) {
        // webOS 10.3.2 (B3) refuses the keys above and answers this only when
        // the request says `subscribe`.
        LunaReply panel;
        if (callAndWait(luna_, "com.webos.service.panelcontroller/getPanelUsageTime",
                        Json::object({{"subscribe", Json::flag(false)}}), panel))
            sources.panelController = panel.response;
    }
    // Only an answer replaces the last: a slow TV keeps the hours it gave before.
    if (!javascriptTruthy(sources.systemProperties["panelUsageTime"]) &&
        !javascriptTruthy(sources.panelController["panelUsageTime"])) {
        sources.systemProperties = cached_.systemProperties;
        sources.panelController = cached_.panelController;
    }
    LunaReply display;
    (void)callAndWait(luna_, "com.webos.service.tv.display/getClearPanelNoiseStatus",
                      Json::object(), display);
    sources.displayStatus = display.response;

    bool answered = false, refused = false;
    const Json protections = readProtections(answered, refused);
    if (protections.isObject()) {
        sources.liveProtections = confirmedProtections(protections);
    } else if (!refused) {
        // The TV was slow, or answered without a value (seen while a client
        // starts): the last reading stands, or nothing is known, rather than off.
        sources.liveProtections = cached_.liveProtections;
    } else {
        const Json fallback = protectionsFromProperties();
        if (fallback.isObject())
            sources.liveProtections = fallback;
    }
    cached_ = sources;
    cachedAt_ = now;
    writesSeen_ = writes;
    std::string error;
    if (!saved.save(Json::object({{"systemProperties", sources.systemProperties},
                                  {"panelController", sources.panelController},
                                  {"displayStatus", sources.displayStatus},
                                  {"liveProtections", sources.liveProtections}}),
                    &error) &&
        logger_)
        logger_->warning("oled: " + error);
    return service::oledStatsObject(sources);
}

} // namespace daemon
} // namespace cleantv
