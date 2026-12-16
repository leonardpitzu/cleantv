#include "daemon/mqtt_publish_payload.hpp"
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace cleantv;
using namespace cleantv::daemon;

namespace {
// Key order differs between writers; compare the sorted forms, numbers as the reader sees them.
std::string canon(const Json &v) {
    if (v.isObject()) {
        std::vector<std::string> keys = v.keys();
        std::sort(keys.begin(), keys.end());
        std::string text = "{";
        for (const std::string &key : keys) text += "\"" + key + "\":" + canon(v[key]) + ",";
        return text + "}";
    }
    if (v.isArray()) {
        std::string text = "[";
        for (const Json &item : v.items()) text += canon(item) + ",";
        return text + "]";
    }
    if (v.isNumber()) {
        char text[64];
        snprintf(text, sizeof(text), "%.9g", v.number());
        return text;
    }
    return v.valid() ? v.dump() : "null";
}
void check(bool condition, const std::string &message) {
    if (!condition) throw std::runtime_error(message);
}

Json stateOf(const Json &payload, const char *key) { return payload[key]["state"]; }

// The thresholds behind the two health entities.
void checkHeadlines() {
    MqttPublishOptions options;
    options.lgRows = Json::array();
    Json stats = Json::parse(R"({"ok":true,"oled":{"hours_since_comp":2,"comp_interval_hours":4,
        "hours_since_refresher":100,"refresher_interval_hours":2000,"failure_alerts":0},
        "temp":60,"appStorage":{"totalMb":1000,"freeMb":500},"emmc":{"wear":"0-10%","eol":"Normal"},
        "remote":{"battery":50},"audio_output":"Optical"})");
    Json out = mqttPublishPayload(stats, options);
    check(stateOf(out, "display_health").string() == "ok", "display ok");
    check(stateOf(out, "system_health").string() == "ok", "system ok");
    check(stateOf(out, "audio").string() == "Optical", "audio state");
    check(out["display_health"]["attributes"]["panel_hours"].dump() == "null" ||
          !out["display_health"]["attributes"].has("panel_hours"), "absent fields are left out");

    stats = Json::parse(R"({"ok":true,"oled":{"hours_since_comp":5,"comp_interval_hours":4,"failure_alerts":0}})");
    check(stateOf(mqttPublishPayload(stats, options), "display_health").string() == "maintenance due",
          "compensation overdue");
    stats = Json::parse(R"({"ok":true,"oled":{"hours_since_comp":5,"comp_interval_hours":4,"failure_alerts":1}})");
    check(stateOf(mqttPublishPayload(stats, options), "display_health").string() == "attention",
          "a failed compensation outranks an overdue one");
    stats = Json::parse(R"({"ok":true,"dimming":"Local dimming"})");
    out = mqttPublishPayload(stats, options);
    check(stateOf(out, "display_health").string() == "ok" &&
          out["display_health"]["attributes"]["panel_dimming"].string() == "Local dimming", "LCD");

    const char *warnings[] = {
        R"({"ok":true,"temp":81})",
        R"({"ok":true,"appStorage":{"totalMb":1000,"freeMb":99}})",
        R"({"ok":true,"emmc":{"wear":"90-100%","eol":"Normal"}})",
        R"({"ok":true,"emmc":{"wear":"10-20%","eol":"Warning"}})",
        R"({"ok":true,"remote":{"battery":14}})"};
    for (const char *text : warnings)
        check(stateOf(mqttPublishPayload(Json::parse(text), options), "system_health").string() == "warning",
              std::string("warning for ") + text);
    stats = Json::parse(R"({"ok":true,"temp":80,"remote":{"battery":15}})");
    check(stateOf(mqttPublishPayload(stats, options), "system_health").string() == "ok", "thresholds are strict");

    options.watch = Json::parse(R"({"today_h":1.5,"today_min":90,"week_min":300,"top_today":"Netflix",
        "apps_today":{"Netflix":90}})");
    out = mqttPublishPayload(Json::parse(R"({"ok":true})"), options);
    check(out["watch_time"]["state"].number() == 90 &&
          out["watch_time"]["attributes"]["apps_today"]["Netflix"].number() == 90, "watch time");
}
} // namespace

int main(int argc, char **argv) {
    try {
        if (argc < 2) throw std::runtime_error("fixture path expected");
        std::ifstream file(argv[1]);
        std::stringstream contents;
        contents << file.rdbuf();
        const Json fixture = Json::parse(contents.str());
        if (!fixture["cases"].isArray() || fixture["cases"].size() == 0)
            throw std::runtime_error("no cases");
        // --write records what the code publishes now as each case's expectation.
        const bool write = argc > 2 && std::string(argv[2]) == "--write";
        Json rewritten = Json::array();
        for (Json c : fixture["cases"].items()) {
            const Json &o = c["options"];
            MqttPublishOptions options;
            options.lgRows = o["lgRows"];
            options.tvOff = o["tvOff"].boolean();
            options.watch = o["watch"];
            options.piccapState = o["piccapState"];
            options.lastApp = o["lastApp"].string();
            options.lastAppId = o["lastAppId"].string();
            const Json actual = mqttPublishPayload(c["stats"], options);
            if (write) {
                c.set("expected", actual);
                rewritten.add(c);
                continue;
            }
            if (canon(actual) != canon(c["expected"]))
                throw std::runtime_error(c["name"].string() + ": got " + actual.dump() +
                                         " expected " + c["expected"].dump());
        }
        if (write) {
            Json out = Json::object();
            out.set("cases", rewritten);
            std::ofstream(argv[1]) << out.dump(false) << "\n";
        }
        checkHeadlines();
        std::printf("mqtt publish payload matches on %zu cases\n", fixture["cases"].size());
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
