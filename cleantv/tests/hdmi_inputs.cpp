#include "service/hdmi_inputs.hpp"
#include <cstdio>
#include <stdexcept>
#include <string>

using namespace cleantv;
using namespace cleantv::service;

namespace {
unsigned checks = 0;

void check(bool value, const char *message) {
    ++checks;
    if (!value)
        throw std::runtime_error(message);
}

Json configdMap(const std::string &assignment) {
    return Json::parse("{\"returnValue\":true,\"configs\":{\"inputMap.videoInputMapIndexInfo0\":["
                       "{\"assignment\":" + assignment + "}]}}");
}
} // namespace

int main() {
    try {
        const Json map = hdmiInputMapFromConfig(
            configdMap("{\"hdmi1\":\"3\",\"hdmi2\":\"2\",\"hdmi3\":\"1\",\"hdmi4\":\"0\"}"));
        check(map["1"].number() == 3 && map["4"].number() == 0, "Configd receiver map");
        check(hdmiInputMapFromConfig(Json::parse("{\"returnValue\":false}"))["2"].number() == 2,
              "Base map fallback on configd refusal");
        check(hdmiInputMapFromConfig(configdMap("{\"hdmi1\":\"none\",\"hdmi2\":\"none\","
                                                "\"hdmi3\":\"none\",\"hdmi4\":\"none\"}"))["1"]
                      .number() == 3,
              "Base map fallback when no input is assigned");

        const Json partial = hdmiInputMapFromConfig(
            configdMap("{\"hdmi1\":\"3\",\"hdmi2\":\"2\",\"hdmi3\":\"1\",\"hdmi4\":\"none\"}"));
        check(partial["1"].number() == 3 && partial["3"].number() == 1 && !partial["4"].valid(),
              "An input the map marks none has no receiver");
        const Json bare = hdmiInputMapFromConfig(Json::parse(
            "{\"returnValue\":true,\"configs\":{},"
            "\"missingConfigs\":[\"inputMap.videoInputMapIndexInfo0\"]}"));
        check(bare["1"].number() == 3 && bare["2"].number() == 2 && bare["3"].number() == 1 &&
                  bare["4"].number() == 0,
              "A TV whose configd has no map takes the base table");
        check(hdmiInputMapFromConfig(Json::parse("{\"returnValue\":false,\"errorText\":\"Unknown method\"}"))["4"].number() == 0 &&
                  hdmiInputMapFromConfig(Json())["1"].number() == 3,
              "A refusal or no answer takes the base table");

        // A C4 names av1 and comp1 too; only HDMI 1 to 4 are read.
        const Json c4 = hdmiInputMapFromConfig(configdMap(
            "{\"hdmi1\":\"3\",\"hdmi2\":\"2\",\"hdmi3\":\"1\",\"hdmi4\":\"0\",\"av1\":\"2\",\"comp1\":\"1\"}"));
        check(c4["1"].number() == 3 && c4["2"].number() == 2 && c4["3"].number() == 1 && c4["4"].number() == 0,
              "a C4's input map puts HDMI 1 to 4 on receivers 3, 2, 1 and 0");
        const Json base = hdmiBaseInputMap();
        check(base["1"].number() == 3 && base["2"].number() == 2 && base["3"].number() == 1 && base["4"].number() == 0,
              "the base table is HDMI 1 to 4 on receivers 3, 2, 1 and 0");

        std::printf("%u native HDMI input checks passed\n", checks);
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
